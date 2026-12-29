#include "mp_interp.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mp::interp
{
    void Copy3(const float src[3], float dst[3]) { std::memcpy(dst, src, sizeof(float) * 3); }
    void Copy4(const float src[4], float dst[4]) { std::memcpy(dst, src, sizeof(float) * 4); }

    float Dist3(const float a[3], const float b[3])
    {
        float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }

    void Lerp3(const float a[3], const float b[3], float t, float out[3])
    {
        out[0] = a[0] + (b[0] - a[0]) * t;
        out[1] = a[1] + (b[1] - a[1]) * t;
        out[2] = a[2] + (b[2] - a[2]) * t;
    }

    void Nlerp4(const float a[4], const float b[4], float t, float out[4])
    {
        // If quaternions point opposite ways, flip one to take the short path.
        float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
        float sign = dot < 0.0f ? -1.0f : 1.0f;
        out[0] = a[0] + (sign * b[0] - a[0]) * t;
        out[1] = a[1] + (sign * b[1] - a[1]) * t;
        out[2] = a[2] + (sign * b[2] - a[2]) * t;
        out[3] = a[3] + (sign * b[3] - a[3]) * t;
        float len = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2] + out[3] * out[3]);
        if (len > 1e-6f)
        {
            out[0] /= len;
            out[1] /= len;
            out[2] /= len;
            out[3] /= len;
        }
        else
        {
            out[0] = 0;
            out[1] = 0;
            out[2] = 0;
            out[3] = 1;
        }
    }

    void Buffer::Reset()
    {
        count = 0;
        hasPose = false;
        std::memset(samples, 0, sizeof(samples));
        std::memset(pos, 0, sizeof(pos));
        std::memset(vel, 0, sizeof(vel));
        rot[0] = 0; rot[1] = 0; rot[2] = 0; rot[3] = 1;
    }

    void Buffer::Push(const mp::proto::PlayerState& state, uint32_t tick, uint64_t recvMs)
    {
        // Insert sorted by tick (small buffer, linear is fine).
        Sample s;
        s.tick = tick;
        s.recvMs = recvMs;
        s.state = state;
        s.valid = true;

        if (count == 0)
        {
            samples[0] = s;
            count = 1;
            return;
        }

        // Drop duplicate/stale tick.
        if (tick <= samples[count - 1].tick)
        {
            // Replace if same tick, otherwise ignore too-old.
            if (tick == samples[count - 1].tick)
                samples[count - 1] = s;
            return;
        }

        if (count < CAP)
        {
            samples[count++] = s;
        }
        else
        {
            // Drop oldest.
            for (size_t i = 1; i < CAP; ++i)
                samples[i - 1] = samples[i];
            samples[CAP - 1] = s;
        }
    }

    bool Buffer::SampleAt(uint64_t nowMs, uint32_t interpDelayMs, mp::proto::PlayerState& out) const
    {
        if (count == 0)
            return false;

        // We map ticks to recvMs for interpolation timing (recvMs is local clock).
        uint64_t renderMs = nowMs > interpDelayMs ? (nowMs - interpDelayMs) : 0;

        // Find bracketing samples by recvMs.
        const Sample* a = nullptr;
        const Sample* b = nullptr;
        for (size_t i = 0; i < count; ++i)
        {
            if (samples[i].recvMs <= renderMs)
                a = &samples[i];
            if (samples[i].recvMs >= renderMs)
            {
                b = &samples[i];
                break;
            }
        }

        if (a && b)
        {
            if (a == b || b->recvMs == a->recvMs)
            {
                out = a->state;
                return true;
            }
            float t = float(double(renderMs - a->recvMs) / double(b->recvMs - a->recvMs));
            t = std::clamp(t, 0.0f, 1.0f);
            out = a->state;
            Lerp3(a->state.pos, b->state.pos, t, out.pos);
            Nlerp4(a->state.rot, b->state.rot, t, out.rot);
            Lerp3(a->state.vel, b->state.vel, t, out.vel);
            out.anim = b->state.anim;
            out.flags = b->state.flags;
            return true;
        }

        if (a)
        {
            // Extrapolate forward from last known sample, clamped.
            out = a->state;
            uint64_t dtMs = renderMs - a->recvMs;
            if (dtMs > 0)
            {
                uint32_t maxExtra = 250;
                if (dtMs > maxExtra)
                    dtMs = maxExtra;
                float dt = float(dtMs) / 1000.0f;
                out.pos[0] = a->state.pos[0] + a->state.vel[0] * dt;
                out.pos[1] = a->state.pos[1] + a->state.vel[1] * dt;
                out.pos[2] = a->state.pos[2] + a->state.vel[2] * dt;
            }
            return true;
        }

        // Only future samples (shouldn't happen often); hold the earliest.
        out = samples[0].state;
        return true;
    }

    void Buffer::SmoothToward(const mp::proto::PlayerState& target, float dtSeconds, bool hard)
    {
        if (!hasPose || hard)
        {
            Copy3(target.pos, pos);
            Copy4(target.rot, rot);
            Copy3(target.vel, vel);
            hasPose = true;
            return;
        }

        float dist = Dist3(pos, target.pos);
        // Teleport/resync threshold: big jumps snap (plan allows for teleport/resync).
        if (dist > 20.0f)
        {
            Copy3(target.pos, pos);
            Copy4(target.rot, rot);
            Copy3(target.vel, vel);
            return;
        }

        // Smooth correction: exponential blend. Faster when far, gentle when close.
        // This gives "no obvious teleport/correction" for normal drift.
        float base = dist > 2.0f ? 12.0f : dist > 0.25f ? 8.0f : 5.0f;
        float t = 1.0f - std::exp(-base * std::max(dtSeconds, 0.0f));
        t = std::clamp(t, 0.0f, 1.0f);
        Lerp3(pos, target.pos, t, pos);
        Nlerp4(rot, target.rot, t, rot);
        Copy3(target.vel, vel);
    }

    void World::PushPlayer(const mp::proto::PlayerState& state, uint32_t tick, uint64_t recvMs)
    {
        if (state.slot >= mp::proto::MAX_PLAYERS)
            return;
        players[state.slot].Push(state, tick, recvMs);
    }

    bool World::ProxyFor(uint32_t slot, uint64_t nowMs, mp::proto::PlayerState& out) const
    {
        if (slot >= mp::proto::MAX_PLAYERS)
            return false;
        return players[slot].SampleAt(nowMs, interpDelayMs, out);
    }

    void World::Reset()
    {
        for (auto& p : players)
            p.Reset();
    }
}

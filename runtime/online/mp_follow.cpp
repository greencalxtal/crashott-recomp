// The game moves an actor with a message (type 25, kind 4, the resolved place at +68), sent once a step by the
// collision manager or by CPhysicsBehaviour::vf08. CPhysicsBehaviour's handler (sub_821472F0) writes the transform,
// the body and the actual speed (which picks the walking clips); CAttacherBehaviour's takes the accessories along.
// A followed character gets that message with the place its own machine says.

#include "mp_follow.h"

#include "mp.h"
#include "../kernel/kernel.h"
#include "../kernel/memory.h"

#include <ppc_config.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <unordered_map>

extern "C" PPC_FUNC(__imp__sub_82090268);  // CActor: sends a message to its behaviours (actor, message)
PPC_EXTERN_FUNC(sub_82095A10);             // the move message (msg, kind, vector, f1, r7)
PPC_EXTERN_FUNC(sub_82095BB0);             // its destructor

namespace
{
    constexpr uint32_t MESSAGE_TYPE = 4, MESSAGE_KIND = 16, MESSAGE_PLACE = 68, MOVE = 25, STEP = 4;
    constexpr uint32_t PHYSICS_FLAGS = 245, PHYSICS_ASLEEP = 0x04, PHYSICS_STILL = 224;
    constexpr uint64_t KEEP_MS = 2500;       // unchanged characters are still sent once a second
    constexpr uint32_t PERIOD_MS = 34, REST_MS = 300;
    constexpr float JUMP = 6.0f;             // further than this it goes there at once
    constexpr float BLEND_MS = 90.0f;

    struct Sample
    {
        uint32_t sent;
        mp::follow::Pose pose;
    };
    struct Track
    {
        std::deque<Sample> samples;
        uint32_t slot = 0;
        uint64_t received = 0, shownAt = 0;
        float error[3]{};
    };
    // How a sender's clock maps to this one's: the smallest delay seen lately, and how much later packets come.
    struct Clock
    {
        bool known = false;
        int64_t offset = 0, next = 0;
        uint64_t nextSince = 0;
        double late = 0, delay = 60;
        uint64_t at = 0;
    };
    struct Target
    {
        uint32_t physics = 0;
        mp::follow::Pose pose;
        bool moved = false;
    };

    std::unordered_map<uint64_t, Track> g_tracks;
    Clock g_clocks[mp::MAX_PLAYERS];
    std::unordered_map<uint32_t, Target> g_targets;
    uint64_t g_stepped = 0, g_finished = 0;

    float LoadF(uint32_t at)
    {
        uint32_t bits = LoadBE32(at);
        float f;
        memcpy(&f, &bits, 4);
        return f;
    }
    void StoreF(uint32_t at, float f)
    {
        uint32_t bits;
        memcpy(&bits, &f, 4);
        StoreBE32(at, bits);
    }

    void Turn(uint32_t actor, const mp::follow::Pose& pose)
    {
        uint32_t xform = LoadBE32(actor + 44);
        for (int row = 0; xform && row < 3; ++row)
            for (int c = 0; c < 3; ++c)
                StoreF(xform + row * 16 + c * 4, pose.axes[row * 3 + c]);
    }

    void Observe(Clock& c, uint32_t sent)
    {
        uint64_t now = mp::NowMs();
        int64_t offset = int64_t(int32_t(uint32_t(now) - sent));
        if (!c.known || offset < c.offset)
            c.offset = offset, c.known = true;
        if (!c.nextSince || offset < c.next)
            c.next = offset, c.nextSince = c.nextSince ? c.nextSince : now;
        if (now - c.nextSince > 5000)  // the clocks drift, a route changes
            c.offset = c.next, c.next = offset, c.nextSince = now;
        double late = double(offset - c.offset);
        c.late = late > c.late ? c.late + (late - c.late) * 0.5 : c.late * 0.995 + late * 0.005;
    }

    double Delay(Clock& c)
    {
        uint64_t now = mp::NowMs();
        double wanted = std::clamp(PERIOD_MS * 1.5 + c.late, 50.0, 250.0);
        double step = c.at ? double(std::min<uint64_t>(now - c.at, 100)) * 0.1 : 0.0;  // the shown time never jumps
        c.delay += std::clamp(wanted - c.delay, -step, step);
        c.at = now;
        return c.delay;
    }
}

namespace mp::follow
{
    bool Enabled()
    {
        static const bool off = [] {
            const char* e = getenv("CRASH_MP_FOLLOW");
            return e && !strcmp(e, "0");
        }();
        return !off;
    }

    void Reset()
    {
        g_tracks.clear();
        g_targets.clear();
        std::fill(std::begin(g_clocks), std::end(g_clocks), Clock{});
    }

    void Add(uint64_t key, uint32_t slot, uint32_t sentMs, const Pose& pose)
    {
        if (slot >= MAX_PLAYERS)
            return;
        for (float f : pose.pos)
            if (!std::isfinite(f))
                return;
        for (float f : pose.axes)
            if (!std::isfinite(f))
                return;
        Observe(g_clocks[slot], sentMs);
        Track& t = g_tracks[key];
        if (t.slot != slot)
            t.samples.clear(), t.slot = slot;
        t.received = NowMs();
        if (!t.samples.empty())
        {
            const Sample& last = t.samples.back();
            int32_t gap = int32_t(sentMs - last.sent);
            if (gap <= 0)
                return;  // late, or twice
            // Only what changes is sent: after a rest it stood where it was until just now.
            if (gap > int32_t(REST_MS))
                t.samples.push_back({ sentMs - PERIOD_MS, last.pose });
        }
        t.samples.push_back({ sentMs, pose });
        while (t.samples.size() > 32)
            t.samples.pop_front();
    }

    bool Get(uint64_t key, uint32_t slot, const float here[3], Pose& out)
    {
        auto it = g_tracks.find(key);
        uint64_t now = NowMs();
        if (it == g_tracks.end() || it->second.slot != slot || it->second.samples.empty() || now - it->second.received > KEEP_MS)
            return false;
        Track& t = it->second;
        Clock& c = g_clocks[slot];
        uint32_t at = uint32_t(int64_t(now) - c.offset - int64_t(Delay(c)));
        while (t.samples.size() > 2 && int32_t(at - t.samples[1].sent) >= 0)
            t.samples.pop_front();
        const Sample& a = t.samples.front();
        const Sample& b = t.samples.size() > 1 ? t.samples[1] : a;
        float k = 0;
        if (&a != &b)
            k = std::clamp(float(int32_t(at - a.sent)) / float(std::max<int32_t>(int32_t(b.sent - a.sent), 1)), 0.0f, 1.0f);
        float far = 0;
        for (int i = 0; i < 3; ++i)
            far += (b.pose.pos[i] - a.pose.pos[i]) * (b.pose.pos[i] - a.pose.pos[i]);
        if (far > JUMP * JUMP)
            k = k >= 1.0f ? 1.0f : 0.0f;
        for (int i = 0; i < 3; ++i)
            out.pos[i] = a.pose.pos[i] + (b.pose.pos[i] - a.pose.pos[i]) * k;
        for (int row = 0; row < 3; ++row)
        {
            float la = 0, lb = 0, l = 0;
            for (int i = row * 3; i < row * 3 + 3; ++i)
            {
                out.axes[i] = a.pose.axes[i] + (b.pose.axes[i] - a.pose.axes[i]) * k;
                la += a.pose.axes[i] * a.pose.axes[i], lb += b.pose.axes[i] * b.pose.axes[i], l += out.axes[i] * out.axes[i];
            }
            float want = std::sqrt(la) + (std::sqrt(lb) - std::sqrt(la)) * k;
            for (int i = row * 3; i < row * 3 + 3; ++i)
                out.axes[i] = l > 1e-4f ? out.axes[i] * want / std::sqrt(l) : b.pose.axes[i];  // a half turn
        }
        out.node = k >= 1.0f ? b.pose.node : a.pose.node;

        float dt = t.shownAt ? float(now - t.shownAt) : 1000.0f;
        if (dt > 150)
        {
            float d = 0;
            for (int i = 0; i < 3; ++i)
                t.error[i] = here[i] - out.pos[i], d += t.error[i] * t.error[i];
            if (d > JUMP * JUMP)
                t.error[0] = t.error[1] = t.error[2] = 0;
        }
        else
            for (float& e : t.error)
                e *= std::exp(-dt / BLEND_MS);
        t.shownAt = now;
        for (int i = 0; i < 3; ++i)
            out.pos[i] += t.error[i];
        return true;
    }

    void Drop(uint64_t key) { g_tracks.erase(key); }

    void Release(uint64_t key)
    {
        if (auto it = g_tracks.find(key); it != g_tracks.end())
            it->second.shownAt = 0;
    }

    void ClearTargets() { g_targets.clear(); }

    void SetTarget(uint32_t actor, uint32_t physics, const Pose& pose)
    {
        g_targets[actor] = { physics, pose, false };
        uint32_t xform = LoadBE32(actor + 44);
        float d = 0;
        for (int i = 0; i < 3; ++i)
            d += std::abs(LoadF(xform + 48 + i * 4) - pose.pos[i]);
        if (d > 0.001f)
        {
            // What sub_82141D88 does: a body at rest is not stepped.
            *g_memory.Translate(physics + PHYSICS_FLAGS) &= uint8_t(~PHYSICS_ASLEEP);
            StoreF(physics + PHYSICS_STILL, 0.0f);
        }
        Turn(actor, pose);
    }

    void Forget(uint32_t actor) { g_targets.erase(actor); }

    void Finish(PPCContext& ctx, uint8_t* base)
    {
        if (g_targets.empty())
            return;
        static uint32_t message = GuestAlloc(256), vector = GuestAlloc(16);
        auto targets = g_targets;
        for (auto& [actor, target] : targets)
        {
            if (target.moved || !message || !vector)
            {
                Turn(actor, target.pose);
                continue;
            }
            for (int i = 0; i < 3; ++i)
                StoreF(vector + i * 4, target.pose.pos[i]);
            // As CPhysicsBehaviour::vf08 sends it for a body the collision manager does not move.
            PPCContext call = ctx;
            call.r3.u64 = message;
            call.r4.u64 = STEP;
            call.r5.u64 = vector;
            call.r7.u64 = 0x8200213C;
            call.f1.f64 = double(LoadF(0x82011E4C));
            sub_82095A10(call, base);
            Turn(actor, target.pose);
            call = ctx;
            call.r3.u64 = actor;
            call.r4.u64 = message;
            __imp__sub_82090268(call, base);
            call = ctx;
            call.r3.u64 = message;
            sub_82095BB0(call, base);
            Turn(actor, target.pose);
            g_finished++;
        }
        g_targets.clear();
    }

    void Counts(uint64_t& stepped, uint64_t& finished)
    {
        stepped = g_stepped, finished = g_finished;
        g_stepped = g_finished = 0;
    }
}

PPC_FUNC(sub_82090268)
{
    if (!g_targets.empty())
        if (auto it = g_targets.find(ctx.r3.u32); it != g_targets.end())
        {
            uint32_t message = ctx.r4.u32;
            if (LoadBE32(message + MESSAGE_TYPE) == MOVE && LoadBE32(message + MESSAGE_KIND) == STEP)
            {
                for (int i = 0; i < 3; ++i)
                    StoreF(message + MESSAGE_PLACE + i * 4, it->second.pose.pos[i]);
                Turn(it->first, it->second.pose);
                it->second.moved = true;
                g_stepped++;
            }
        }
    __imp__sub_82090268(ctx, base);
}

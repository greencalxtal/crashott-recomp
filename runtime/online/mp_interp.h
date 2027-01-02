#pragma once

// Remote-player snapshot interpolation buffer (docs/internals/online-hybrid-plan.md).
// Keeps timestamped player states and samples a smoothed proxy state for rendering.

#include "mp_proto.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace mp::interp
{
    struct Sample
    {
        uint32_t tick = 0;
        uint64_t recvMs = 0;
        mp::proto::PlayerState state{};
        bool valid = false;
    };

    struct Buffer
    {
        static constexpr size_t CAP = 64;
        Sample samples[CAP]{};
        size_t count = 0;

        // Smoothing state for the rendered proxy.
        bool hasPose = false;
        float pos[3]{};
        float rot[4]{0, 0, 0, 1};
        float vel[3]{};

        void Push(const mp::proto::PlayerState& state, uint32_t tick, uint64_t recvMs);
        // Sample a position/rotation for "render time". interpDelayMs is how far behind real time we render.
        // Returns true if a sample was produced.
        bool SampleAt(uint64_t nowMs, uint32_t interpDelayMs, mp::proto::PlayerState& out) const;
        // Advance the smoothed visual pose toward `target`. Never snaps unless `hard`.
        void SmoothToward(const mp::proto::PlayerState& target, float dtSeconds, bool hard = false);

        void Reset();
    };

    struct World
    {
        Buffer players[mp::proto::MAX_PLAYERS];
        uint32_t interpDelayMs = 120;  // 100-150ms per plan
        uint32_t maxExtrapolateMs = 250;

        void PushPlayer(const mp::proto::PlayerState& state, uint32_t tick, uint64_t recvMs);
        bool ProxyFor(uint32_t slot, uint64_t nowMs, mp::proto::PlayerState& out) const;
        void Reset();
    };

    // Small math helpers (public for tests/harness use).
    void Lerp3(const float a[3], const float b[3], float t, float out[3]);
    void Nlerp4(const float a[4], const float b[4], float t, float out[4]);
    float Dist3(const float a[3], const float b[3]);
    void Copy3(const float src[3], float dst[3]);
    void Copy4(const float src[4], float dst[4]);
}

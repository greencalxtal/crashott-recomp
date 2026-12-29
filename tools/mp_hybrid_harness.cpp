// Standalone harness for the hybrid MP channel/interpolation (docs/internals/online-hybrid-plan.md).
// Simulates lag/loss/jitter and measures correction count, position error, event consistency.
// Build: g++ -std=c++20 -I. -Iruntime -o /tmp/mp_hybrid_harness tools/mp_hybrid_harness.cpp
// Run:   /tmp/mp_hybrid_harness

#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <cmath>
#include <random>
#include <vector>
#include <algorithm>

extern "C" void Log(const char* fmt, ...) { va_list ap; va_start(ap, fmt); vprintf(fmt, ap); printf("\n"); va_end(ap); }

#include "runtime/online/mp_channel.cpp"
#include "runtime/online/mp_interp.cpp"
#include "runtime/online/mp_hybrid.cpp"

struct SimConfig {
    int durationMs = 10000;
    int tickMs = 16;       // 60hz
    int snapHz = 20;
    int latencyMs = 80;
    int jitterMs = 30;
    int lossPct = 5;
    int freezeEveryMs = 0; // 0 = no freeze
    int freezeMs = 0;
};

struct InFlight {
    uint64_t deliverAt = 0;
    std::vector<uint8_t> bytes;
};

static bool Drop(std::mt19937& rng, int pct) {
    if (pct <= 0) return false;
    return std::uniform_int_distribution<int>(0, 99)(rng) < pct;
}

static void Run(const char* name, SimConfig cfg) {
    using namespace mp;
    std::mt19937 rng(12345);
    hybrid::PeerState host, client;
    hybrid::Reset(host);
    hybrid::Reset(client);
    host.interp.interpDelayMs = 120;
    client.interp.interpDelayMs = 120;

    std::vector<InFlight> toClient, toHost;

    float hostPos[3] = {0,0,0};
    float clientProxy[3] = {0,0,0};
    bool haveProxy = false;

    int snapInterval = std::max(1, 1000 / cfg.snapHz);
    uint64_t lastSnap = 0;
    uint64_t nextFreeze = cfg.freezeEveryMs > 0 ? (uint64_t)cfg.freezeEveryMs : 0;
    uint64_t freezeUntil = 0;

    uint64_t corrections = 0;
    double maxErr = 0;
    double sumErr = 0;
    uint64_t errSamples = 0;
    uint64_t deliveredSnaps = 0;
    uint64_t sentSnaps = 0;

    for (int t = 0; t <= cfg.durationMs; t += cfg.tickMs) {
        uint64_t now = (uint64_t)t;

        // Host "simulation": move in a circle.
        float phase = t * 0.002f;
        hostPos[0] = std::cos(phase) * 5.0f;
        hostPos[1] = 0.0f;
        hostPos[2] = std::sin(phase) * 5.0f;

        // Freeze simulation (stall)
        bool frozen = (freezeUntil && now < freezeUntil);
        if (!frozen && nextFreeze && now >= nextFreeze) {
            freezeUntil = now + (uint64_t)cfg.freezeMs;
            nextFreeze = now + (uint64_t)cfg.freezeEveryMs;
            frozen = true;
        }

        // Host sends snapshots.
        if (!frozen && now - lastSnap >= (uint64_t)snapInterval) {
            lastSnap = now;
            proto::PlayerState ps{};
            ps.slot = 0;
            ps.flags = 1;
            ps.pos[0]=hostPos[0]; ps.pos[1]=hostPos[1]; ps.pos[2]=hostPos[2];
            ps.rot[3]=1;
            // velocity estimate
            ps.vel[0] = -std::sin(phase) * 5.0f * 0.002f * 1000.0f;
            ps.vel[2] =  std::cos(phase) * 5.0f * 0.002f * 1000.0f;
            auto payload = hybrid::EncodePlayerSnapshot((uint32_t)(now / cfg.tickMs), &ps, 1);
            auto wire = hybrid::BuildPacket(host, proto::Channel::Unreliable, proto::Msg::Snapshot, 0, (uint32_t)(now/cfg.tickMs), payload, now);
            if (!wire.empty()) {
                sentSnaps++;
                if (!Drop(rng, cfg.lossPct)) {
                    int jitter = cfg.jitterMs > 0 ? std::uniform_int_distribution<int>(0, cfg.jitterMs)(rng) : 0;
                    toClient.push_back({now + (uint64_t)cfg.latencyMs + (uint64_t)jitter, wire});
                }
            }
        }

        // Deliver to client.
        for (auto it = toClient.begin(); it != toClient.end();) {
            if (it->deliverAt <= now) {
                channel::Header h; const uint8_t* pl=nullptr; size_t psz=0;
                if (hybrid::AcceptPacket(client, it->bytes.data(), it->bytes.size(), h, pl, psz)) {
                    if (h.msg == proto::Msg::Snapshot) {
                        uint32_t tick=0; std::vector<proto::PlayerState> players;
                        if (hybrid::DecodePlayerSnapshot(pl, psz, tick, players)) {
                            hybrid::IngestSnapshot(client, tick, now, players);
                            deliveredSnaps++;
                        }
                    }
                }
                it = toClient.erase(it);
            } else ++it;
        }

        // Client samples proxy.
        proto::PlayerState out{};
        if (hybrid::SampleProxy(client, 0, now, out)) {
            float err = std::sqrt((out.pos[0]-hostPos[0])*(out.pos[0]-hostPos[0]) + (out.pos[2]-hostPos[2])*(out.pos[2]-hostPos[2]));
            if (haveProxy) {
                float jump = std::sqrt((out.pos[0]-clientProxy[0])*(out.pos[0]-clientProxy[0]) + (out.pos[2]-clientProxy[2])*(out.pos[2]-clientProxy[2]));
                if (jump > 0.5f) corrections++;
            }
            clientProxy[0]=out.pos[0]; clientProxy[1]=out.pos[1]; clientProxy[2]=out.pos[2];
            haveProxy = true;
            maxErr = std::max(maxErr, (double)err);
            sumErr += err;
            errSamples++;
        }

        // Resends (none expected for unreliable snapshots, but exercises code).
        std::vector<std::vector<uint8_t>> resends;
        host.channel.CollectResends(now, resends);
    }

    double avgErr = errSamples ? sumErr / (double)errSamples : 0.0;
    printf("=== %s ===\n", name);
    printf("  sentSnaps=%llu delivered=%llu loss=%d%% latency=%dms jitter=%dms freeze=%dms/%dms\n",
        (unsigned long long)sentSnaps, (unsigned long long)deliveredSnaps, cfg.lossPct, cfg.latencyMs, cfg.jitterMs, cfg.freezeMs, cfg.freezeEveryMs);
    printf("  corrections(>0.5u jump)=%llu avgErr=%.3f maxErr=%.3f samples=%llu\n",
        (unsigned long long)corrections, avgErr, maxErr, (unsigned long long)errSamples);
    printf("  channel(host): sent=%llu recv=%llu resent=%llu acked=%llu dup=%llu stale=%llu\n",
        (unsigned long long)host.channel.sent, (unsigned long long)host.channel.received,
        (unsigned long long)host.channel.resent, (unsigned long long)host.channel.acked,
        (unsigned long long)host.channel.duplicates, (unsigned long long)host.channel.droppedStale);
}

int main() {
    SimConfig good; good.latencyMs=30; good.jitterMs=5; good.lossPct=1;
    Run("good", good);

    SimConfig bad; bad.latencyMs=120; bad.jitterMs=60; bad.lossPct=10;
    Run("bad", bad);

    SimConfig freeze; freeze.latencyMs=80; freeze.jitterMs=30; freeze.lossPct=5; freeze.freezeEveryMs=2000; freeze.freezeMs=500;
    Run("freeze", freeze);
    return 0;
}

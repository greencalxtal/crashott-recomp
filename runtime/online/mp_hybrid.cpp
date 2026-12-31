#include "mp_hybrid.h"

#include "../diagnostics.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace mp::hybrid
{
    Model ActiveModel()
    {
        static Model model = [] {
            // Hybrid unless asked otherwise: a session opened from the menu has no environment of its own.
            const char* e = getenv("CRASH_MP_MODEL");
            if (e && strcmp(e, "mirror") == 0)
                return Model::Mirror;
            if (e && strcmp(e, "hybrid") == 0)
                return Model::Hybrid;
            const char* h = getenv("CRASH_MP_HYBRID");
            return h && !strcmp(h, "0") ? Model::Mirror : Model::Hybrid;
        }();
        return model;
    }

    bool Enabled() { return ActiveModel() == Model::Hybrid; }

    PeerState& Peer(uint32_t slot)
    {
        static PeerState peers[mp::proto::MAX_PLAYERS];
        if (slot >= mp::proto::MAX_PLAYERS)
            slot = 0;
        return peers[slot];
    }

    PeerState& State() { return Peer(0); }

    static void Put16(std::vector<uint8_t>& out, uint16_t v) { channel::Put16(out, v); }
    static void Put32(std::vector<uint8_t>& out, uint32_t v) { channel::Put32(out, v); }
    static void PutF(std::vector<uint8_t>& out, float f) { channel::PutF(out, f); }
    static uint16_t Get16(const uint8_t* p) { return channel::Get16(p); }
    static uint32_t Get32(const uint8_t* p) { return channel::Get32(p); }
    static float GetF(const uint8_t* p) { return channel::GetF(p); }

    std::vector<uint8_t> EncodeInputBundle(uint8_t slot, uint32_t tick, const mp::proto::InputSample* samples, size_t count)
    {
        std::vector<uint8_t> out;
        if (count > mp::proto::MAX_INPUTS)
            count = mp::proto::MAX_INPUTS;
        out.reserve(8 + count * 16);
        out.push_back(slot);
        out.push_back(uint8_t(count));
        Put16(out, 0); // reserved
        Put32(out, tick);
        for (size_t i = 0; i < count; ++i)
        {
            Put32(out, samples[i].tick);
            Put16(out, samples[i].buttons);
            // 2 bytes padding/reserved to keep 4-byte alignment
            Put16(out, 0);
            // pack axes as 4 int16s
            out.push_back(uint8_t(uint16_t(samples[i].lx) >> 8));
            out.push_back(uint8_t(uint16_t(samples[i].lx)));
            out.push_back(uint8_t(uint16_t(samples[i].ly) >> 8));
            out.push_back(uint8_t(uint16_t(samples[i].ly)));
            out.push_back(uint8_t(uint16_t(samples[i].rx) >> 8));
            out.push_back(uint8_t(uint16_t(samples[i].rx)));
            out.push_back(uint8_t(uint16_t(samples[i].ry) >> 8));
            out.push_back(uint8_t(uint16_t(samples[i].ry)));
        }
        return out;
    }

    bool DecodeInputBundle(const uint8_t* payload, size_t size, uint8_t& slot, uint32_t& tick,
                           std::vector<mp::proto::InputSample>& out)
    {
        if (!payload || size < 8)
            return false;
        slot = payload[0];
        uint8_t count = payload[1];
        tick = Get32(payload + 4);
        out.clear();
        out.reserve(count);
        const size_t stride = 16;
        if (size < 8 + size_t(count) * stride)
            return false;
        for (uint8_t i = 0; i < count; ++i)
        {
            const uint8_t* p = payload + 8 + size_t(i) * stride;
            mp::proto::InputSample s{};
            s.tick = Get32(p);
            s.buttons = Get16(p + 4);
            auto read16 = [&](size_t off) -> int16_t {
                return int16_t(uint16_t((p[off] << 8) | p[off + 1]));
            };
            s.lx = read16(8);
            s.ly = read16(10);
            s.rx = read16(12);
            s.ry = read16(14);
            out.push_back(s);
        }
        return true;
    }

    std::vector<uint8_t> EncodePlayerSnapshot(uint32_t tick, const mp::proto::PlayerState* players, size_t count)
    {
        std::vector<uint8_t> out;
        if (count > mp::proto::MAX_PLAYERS)
            count = mp::proto::MAX_PLAYERS;
        // header: tick(4) + count(1) + reserved(3)
        out.reserve(8 + count * 72);
        Put32(out, tick);
        out.push_back(uint8_t(count));
        out.push_back(0);
        out.push_back(0);
        out.push_back(0);
        for (size_t i = 0; i < count; ++i)
        {
            const auto& p = players[i];
            out.push_back(p.slot);
            out.push_back(p.flags);
            Put16(out, p.anim);
            Put32(out, p.actorNameHi);
            Put32(out, p.actorNameLo);
            Put32(out, p.mountNameHi);
            Put32(out, p.mountNameLo);
            for (int k = 0; k < 3; ++k) PutF(out, p.pos[k]);
            for (int k = 0; k < 4; ++k) PutF(out, p.rot[k]);
            for (int k = 0; k < 3; ++k) PutF(out, p.vel[k]);
        }
        return out;
    }

    bool DecodePlayerSnapshot(const uint8_t* payload, size_t size, uint32_t& tick,
                              std::vector<mp::proto::PlayerState>& out)
    {
        if (!payload || size < 8)
            return false;
        tick = Get32(payload);
        uint8_t count = payload[4];
        if (count > mp::proto::MAX_PLAYERS)
            return false;
        const size_t stride = 64; // 1+1+2 + 4*4 + 3*4 + 4*4 + 3*4 = 4 + 16 + 12 + 16 + 12 = 60? let's compute carefully
        // Actual layout: slot(1)+flags(1)+anim(2)+actorHi(4)+actorLo(4)+mountHi(4)+mountLo(4)+pos(12)+rot(16)+vel(12) = 60 bytes
        // We'll use 60.
        const size_t actual = 60;
        if (size < 8 + size_t(count) * actual)
            return false;
        out.clear();
        out.reserve(count);
        for (uint8_t i = 0; i < count; ++i)
        {
            const uint8_t* p = payload + 8 + size_t(i) * actual;
            mp::proto::PlayerState s{};
            s.slot = p[0];
            s.flags = p[1];
            s.anim = Get16(p + 2);
            s.actorNameHi = Get32(p + 4);
            s.actorNameLo = Get32(p + 8);
            s.mountNameHi = Get32(p + 12);
            s.mountNameLo = Get32(p + 16);
            const uint8_t* f = p + 20;
            for (int k = 0; k < 3; ++k) { s.pos[k] = GetF(f); f += 4; }
            for (int k = 0; k < 4; ++k) { s.rot[k] = GetF(f); f += 4; }
            for (int k = 0; k < 3; ++k) { s.vel[k] = GetF(f); f += 4; }
            out.push_back(s);
        }
        return true;
    }

    std::vector<uint8_t> BuildPacket(PeerState& ps, mp::proto::Channel ch, mp::proto::Msg msg, uint8_t slot,
                                     uint32_t tick, const std::vector<uint8_t>& payload, uint64_t nowMs)
    {
        return ps.channel.Build(ch, msg, slot, tick, payload.empty() ? nullptr : payload.data(), payload.size(), nowMs);
    }

    bool AcceptPacket(PeerState& ps, const uint8_t* data, size_t size, channel::Header& outHeader,
                      const uint8_t*& outPayload, size_t& outPayloadSize)
    {
        if (!channel::Decode(data, size, outHeader, outPayload, outPayloadSize))
            return false;
        bool ok = ps.channel.Accept(outHeader);
        if (!ok)
            return false;
        return ok;
    }

    bool SampleProxy(PeerState& ps, uint32_t slot, uint64_t nowMs, mp::proto::PlayerState& out)
    {
        bool ok = ps.interp.ProxyFor(slot, nowMs, out);
        if (ok)
            ps.metrics.proxySamples++;
        else
            ps.metrics.proxyStarved++;
        return ok;
    }

    void IngestSnapshot(PeerState& ps, uint32_t tick, uint64_t nowMs, const std::vector<mp::proto::PlayerState>& players)
    {
        ps.lastSnapshotTick = tick;
        ps.metrics.snapshotsRecv++;
        for (const auto& p : players)
            ps.interp.PushPlayer(p, tick, nowMs);
    }

    // Chunk layout: tick (4), index (1), chunk count (1), entries in this chunk (2), then per entry (28 bytes):
    // name hi (4), name lo (4), hitpoints (float), kind (4), position (3 floats). An empty world is one chunk with
    // no entries. A chunk is 8 + 32 * 28 = 904 bytes at most.
    constexpr size_t DIGEST_ENTRY = 28;

    std::vector<std::vector<uint8_t>> EncodeWorldDigest(uint32_t tick, const DigestEntry* entries, size_t count)
    {
        size_t chunks = std::max<size_t>(1, (count + DIGEST_PER_CHUNK - 1) / DIGEST_PER_CHUNK);
        std::vector<std::vector<uint8_t>> out;
        if (chunks > 255)
            return out;  // 16320 actors: far beyond a level, not sent
        out.reserve(chunks);
        for (size_t c = 0; c < chunks; ++c)
        {
            size_t first = c * DIGEST_PER_CHUNK;
            size_t n = std::min(DIGEST_PER_CHUNK, count > first ? count - first : size_t(0));
            std::vector<uint8_t> pkt;
            pkt.reserve(8 + n * DIGEST_ENTRY);
            Put32(pkt, tick);
            pkt.push_back(uint8_t(c));
            pkt.push_back(uint8_t(chunks));
            Put16(pkt, uint16_t(n));
            for (size_t i = 0; i < n; ++i)
            {
                const DigestEntry& e = entries[first + i];
                Put32(pkt, uint32_t(e.name >> 32));
                Put32(pkt, uint32_t(e.name));
                PutF(pkt, e.hitpoints);
                Put32(pkt, e.kind);
                PutF(pkt, e.pos[0]);
                PutF(pkt, e.pos[1]);
                PutF(pkt, e.pos[2]);
            }
            out.push_back(std::move(pkt));
        }
        return out;
    }

    bool DecodeWorldDigestChunk(const uint8_t* payload, size_t size, uint32_t& tick, uint8_t& index, uint8_t& chunks,
                                std::vector<DigestEntry>& out)
    {
        if (!payload || size < 8)
            return false;
        tick = Get32(payload);
        index = payload[4];
        chunks = payload[5];
        size_t n = Get16(payload + 6);
        if (chunks == 0 || index >= chunks || n > DIGEST_PER_CHUNK || size < 8 + n * DIGEST_ENTRY)
            return false;
        out.clear();
        out.reserve(n);
        for (size_t i = 0; i < n; ++i)
        {
            const uint8_t* p = payload + 8 + i * DIGEST_ENTRY;
            DigestEntry e;
            e.name = (uint64_t(Get32(p)) << 32) | Get32(p + 4);
            e.hitpoints = GetF(p + 8);
            e.kind = Get32(p + 12);
            e.pos[0] = GetF(p + 16);
            e.pos[1] = GetF(p + 20);
            e.pos[2] = GetF(p + 24);
            out.push_back(e);
        }
        return true;
    }

    void MaybeLogMetrics(PeerState& ps, uint64_t nowMs)
    {
        static uint64_t last = 0;
        if (nowMs - last < 5000)
            return;
        last = nowMs;

        // Aggregate across active peers (host has per-client peers; client uses peer 0).
        Metrics m{};
        uint64_t sent=0,recv=0,resent=0,acked=0,dup=0,stale=0; size_t relQ=0; int active=0;
        for (uint32_t i = 0; i < mp::proto::MAX_PLAYERS; ++i)
        {
            PeerState& p = Peer(i);
            if (!p.active) continue;
            active++;
            m.inputsRecv += p.metrics.inputsRecv;
            m.snapshotsRecv += p.metrics.snapshotsRecv;
            m.inputsSent += p.metrics.inputsSent;
            m.snapshotsSent += p.metrics.snapshotsSent;
            m.corrections += p.metrics.corrections;
            m.hardCorrections += p.metrics.hardCorrections;
            m.maxCorrectionDist = std::max(m.maxCorrectionDist, p.metrics.maxCorrectionDist);
            m.proxySamples += p.metrics.proxySamples;
            m.proxyStarved += p.metrics.proxyStarved;
            sent += p.channel.sent; recv += p.channel.received; resent += p.channel.resent;
            acked += p.channel.acked; dup += p.channel.duplicates; stale += p.channel.droppedStale;
            relQ += p.channel.reliable.size();
        }
        // Fallback to passed peer if none marked active.
        if (active == 0) {
            m = ps.metrics;
            sent = ps.channel.sent; recv = ps.channel.received; resent = ps.channel.resent;
            acked = ps.channel.acked; dup = ps.channel.duplicates; stale = ps.channel.droppedStale;
            relQ = ps.channel.reliable.size();
        }
        Log("[mp][hybrid] peers=%d in/snap in=%llu/%llu sent(in/snap)=%llu/%llu corr=%llu hard=%llu maxCorr=%.2f proxy(ok/starve)=%llu/%llu "
            "ch(sent/recv/resent/acked/dup/stale)=%llu/%llu/%llu/%llu/%llu/%llu relQ=%zu",
            active,
            (unsigned long long)m.inputsRecv, (unsigned long long)m.snapshotsRecv,
            (unsigned long long)m.inputsSent, (unsigned long long)m.snapshotsSent,
            (unsigned long long)m.corrections, (unsigned long long)m.hardCorrections,
            m.maxCorrectionDist,
            (unsigned long long)m.proxySamples, (unsigned long long)m.proxyStarved,
            (unsigned long long)sent, (unsigned long long)recv, (unsigned long long)resent,
            (unsigned long long)acked, (unsigned long long)dup, (unsigned long long)stale,
            relQ);
    }

    std::vector<uint8_t> EncodeSyncCheck(uint32_t tick, uint32_t hash)
    {
        std::vector<uint8_t> out;
        out.reserve(8);
        Put32(out, tick);
        Put32(out, hash);
        return out;
    }

    bool DecodeSyncCheck(const uint8_t* payload, size_t size, uint32_t& tick, uint32_t& hash)
    {
        if (!payload || size < 8)
            return false;
        tick = Get32(payload);
        hash = Get32(payload + 4);
        return true;
    }

    uint32_t HashPlayers(const mp::proto::PlayerState* players, size_t count)
    {
        // FNV-1a over quantized player state (position/flags/slot). Deterministic across machines.
        uint32_t h = 2166136261u;
        auto mix = [&](uint32_t v) { h ^= v; h *= 16777619u; };
        mix(uint32_t(count));
        for (size_t i = 0; i < count; ++i)
        {
            const auto& p = players[i];
            mix(p.slot);
            mix(p.flags);
            mix(p.actorNameHi);
            mix(p.actorNameLo);
            auto q = [](float f) -> uint32_t { return uint32_t(int32_t(std::lround(f * 100.0f))); };
            mix(q(p.pos[0])); mix(q(p.pos[1])); mix(q(p.pos[2]));
        }
        return h;
    }

    void Reset(PeerState& ps)
    {
        ps = PeerState{};
        ps.active = true;
    }
}

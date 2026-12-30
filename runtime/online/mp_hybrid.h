#pragma once

// Hybrid predictive model scaffolding (docs/internals/online-hybrid-plan.md).
// Runs alongside the existing mirror net code when CRASH_MP_MODEL=hybrid.
// Phase 0/1: channel+ack, tick-stamped inputs, snapshot encode/decode, remote proxy interpolation.

#include "mp_channel.h"
#include "mp_interp.h"
#include "mp_proto.h"

#include <cstdint>
#include <vector>

namespace mp::hybrid
{
    enum class Model { Mirror, Hybrid };

    Model ActiveModel();
    bool Enabled();

    struct Metrics
    {
        uint64_t inputsSent = 0;
        uint64_t inputsRecv = 0;
        uint64_t snapshotsSent = 0;
        uint64_t snapshotsRecv = 0;
        uint64_t corrections = 0;
        uint64_t hardCorrections = 0;
        uint64_t proxySamples = 0;
        uint64_t proxyStarved = 0;
        double maxCorrectionDist = 0.0;
        double sumCorrectionDist = 0.0;
    };

    struct PeerState
    {
        bool active = false;
        channel::Peer channel;
        interp::World interp;
        Metrics metrics;
        uint32_t lastInputTick = 0;
        uint32_t lastSnapshotTick = 0;
        uint64_t lastRecvMs = 0;
    };

    // Per-peer state (indexed by remote slot). Slot 0 is reserved for "the host" from a client perspective.
    // One PeerState is one link: its channel (sequence, ack) is the only numbering on that link. The host uses
    // Peer(slot) for everything it sends to that player (never State()); a client uses State() for its single link.
    PeerState& Peer(uint32_t slot);
    PeerState& State(); // the client's link to the host (slot 0)

    // Encode/decode hybrid payloads.
    std::vector<uint8_t> EncodeInputBundle(uint8_t slot, uint32_t tick, const mp::proto::InputSample* samples, size_t count);
    bool DecodeInputBundle(const uint8_t* payload, size_t size, uint8_t& slot, uint32_t& tick,
                           std::vector<mp::proto::InputSample>& out);

    std::vector<uint8_t> EncodePlayerSnapshot(uint32_t tick, const mp::proto::PlayerState* players, size_t count);
    bool DecodePlayerSnapshot(const uint8_t* payload, size_t size, uint32_t& tick,
                              std::vector<mp::proto::PlayerState>& out);

    // Build a wire packet (header+payload) for a message.
    std::vector<uint8_t> BuildPacket(PeerState& ps, mp::proto::Channel ch, mp::proto::Msg msg, uint8_t slot,
                                     uint32_t tick, const std::vector<uint8_t>& payload, uint64_t nowMs);

    // Feed a received raw datagram. Returns false if it should be ignored.
    bool AcceptPacket(PeerState& ps, const uint8_t* data, size_t size, channel::Header& outHeader,
                      const uint8_t*& outPayload, size_t& outPayloadSize);

    // Remote proxy sampling: returns smoothed position for slot, or false.
    bool SampleProxy(PeerState& ps, uint32_t slot, uint64_t nowMs, mp::proto::PlayerState& out);

    // Push a received snapshot's player states into interpolation buffer.
    void IngestSnapshot(PeerState& ps, uint32_t tick, uint64_t nowMs, const std::vector<mp::proto::PlayerState>& players);

    // Sync check (Riders-style): cheap rolling hash of key player/world state to detect divergence.
    std::vector<uint8_t> EncodeSyncCheck(uint32_t tick, uint32_t hash);
    bool DecodeSyncCheck(const uint8_t* payload, size_t size, uint32_t& tick, uint32_t& hash);
    uint32_t HashPlayers(const mp::proto::PlayerState* players, size_t count);

    // World digest (diagnostic): the host's actors, name + hitpoints, split in chunks of DIGEST_PER_CHUNK so each
    // packet stays under the MTU. Every chunk carries the tick, its index and the chunk count, so a client can
    // rebuild the whole digest from the chunks it got (a lost chunk drops that digest only).
    struct DigestEntry
    {
        uint64_t name = 0;
        float hitpoints = -1.0f;
        uint32_t kind = 0;     // the actor's controller vtable (its class: private/symbols has the name)
        float pos[3] = {};
    };
    constexpr size_t DIGEST_PER_CHUNK = 32;
    std::vector<std::vector<uint8_t>> EncodeWorldDigest(uint32_t tick, const DigestEntry* entries, size_t count);
    bool DecodeWorldDigestChunk(const uint8_t* payload, size_t size, uint32_t& tick, uint8_t& index, uint8_t& chunks,
                                std::vector<DigestEntry>& out);

    // Metrics/logging.
    void MaybeLogMetrics(PeerState& ps, uint64_t nowMs);
    void Reset(PeerState& ps);
}

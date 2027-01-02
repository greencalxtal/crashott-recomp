#pragma once

// Reliable/unreliable channel layer over mp_net UDP (docs/internals/online-hybrid-plan.md).
// Pure transport logic: no game state. Used by the hybrid net path.

#include "mp_proto.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace mp::channel
{
    constexpr uint32_t PROTOCOL = mp::proto::MAGIC;  // "PMH1"
    constexpr uint8_t VERSION = 1;
    constexpr size_t HEADER_SIZE = 24;
    constexpr size_t MAX_PACKET = 1200;
    constexpr uint32_t RESEND_MS = 120;
    constexpr int RESEND_LIMIT = 64;
    // Packets in a row that are too far behind to be tracked before the other end is taken to have restarted its
    // numbering (a new session on that link): the numbering starts again from the next packet. At 60 a second, ~1 s.
    constexpr uint32_t RESTART_RUN = 64;

    struct Header
    {
        uint32_t magic = PROTOCOL;
        uint8_t version = VERSION;
        mp::proto::Channel channel = mp::proto::Channel::Unreliable;
        mp::proto::Msg msg = mp::proto::Msg::Hello;
        uint8_t slot = 0;
        uint32_t seq = 0;
        uint32_t ack = 0;
        uint32_t ackBits = 0;
        uint32_t tick = 0;
    };

    struct Packet
    {
        Header header;
        std::vector<uint8_t> payload;
    };

    struct Pending
    {
        uint32_t seq = 0;
        uint64_t nextSendMs = 0;
        std::vector<uint8_t> bytes;  // full wire packet (header + payload)
    };

    // Per-peer channel state. One instance per remote peer.
    struct Peer
    {
        uint32_t localSeq = 0;
        uint32_t remoteSeq = 0;
        bool hasRemote = false;
        uint32_t ackBits = 0;  // bit i set => remoteSeq-1-i received
        uint32_t staleRun = 0;  // packets in a row too far behind remoteSeq (see RESTART_RUN)

        std::deque<Pending> reliable;  // unacked reliable packets

        // Metrics
        uint64_t sent = 0;
        uint64_t received = 0;
        uint64_t droppedStale = 0;
        uint64_t resent = 0;
        uint64_t acked = 0;
        uint64_t duplicates = 0;

        uint32_t NextSeq() { return ++localSeq; }

        // Build a wire packet. For reliable messages, also queues for resend.
        std::vector<uint8_t> Build(mp::proto::Channel channel, mp::proto::Msg msg, uint8_t slot, uint32_t tick,
                                   const void* payload, size_t size, uint64_t nowMs);

        // Process an incoming header: update ack state. Returns false if the packet is a stale/duplicate
        // unreliable packet that should be ignored. Reliable duplicates are detected but still return true
        // for ack processing (caller may drop payload).
        bool Accept(const Header& h);

        // Packets due for resend (reliable). Caller should send them.
        void CollectResends(uint64_t nowMs, std::vector<std::vector<uint8_t>>& out);

        bool IsDuplicateReliable(const Header& h) const;
    };

    // Wire encoding (big-endian, matches existing mp_net style).
    void Put16(std::vector<uint8_t>& out, uint16_t v);
    void Put32(std::vector<uint8_t>& out, uint32_t v);
    void Put32(uint8_t* p, uint32_t v);
    void PutF(std::vector<uint8_t>& out, float f);
    uint16_t Get16(const uint8_t* p);
    uint32_t Get32(const uint8_t* p);
    float GetF(const uint8_t* p);

    bool Encode(const Header& h, const void* payload, size_t size, std::vector<uint8_t>& out);
    bool Decode(const uint8_t* data, size_t size, Header& h, const uint8_t*& payload, size_t& payloadSize);
}

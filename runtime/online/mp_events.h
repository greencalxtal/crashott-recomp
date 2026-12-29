#pragma once

// Reliable, ordered message stream to one peer, for game events that must not be lost or reordered
// (objective steps, pickups). Pure transport: no game state and no sockets, so it is testable on its own
// (tools/tests/mp_events_test.cpp). One Stream per remote peer; not thread safe (game thread only).

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <vector>

namespace mp::events
{
    constexpr uint32_t MAGIC = 0x434D4531;  // "CME1", first 4 bytes (big-endian) of every datagram
    constexpr size_t MAX_DATAGRAM = 1000;   // a datagram is never longer
    constexpr size_t MAX_PAYLOAD = 900;     // one message's payload is never longer
    constexpr uint64_t RESEND_MS = 100;

    bool IsPacket(const uint8_t* data, size_t size);
    uint8_t SenderSlot(const uint8_t* data, size_t size);  // the sender's player slot (0 if not a packet)

    class Stream
    {
    public:
        using Deliver = std::function<void(uint8_t type, const uint8_t* payload, size_t size)>;
        using SendFn = std::function<void(const uint8_t* data, size_t size)>;

        // Queues a message; false if it is longer than MAX_PAYLOAD. It goes out on the next Tick and is
        // sent again every RESEND_MS until the peer acknowledges it. The queue is never truncated.
        bool Send(uint8_t type, const void* payload, size_t size);
        // A datagram from the peer (IsPacket): processes its ack and delivers, once and in order, every
        // message that is now next in sequence. Malformed data is ignored.
        void Receive(const uint8_t* data, size_t size, const Deliver& deliver);
        // Sends what is due (new or unacknowledged messages, or a bare ack if one is owed).
        void Tick(uint64_t nowMs, uint8_t mySlot, const SendFn& send);
        // Forgets everything and starts a new generation: the peer notices and restarts its receiving.
        void Reset();
        size_t Unacked() const { return outgoing_.size(); }

    private:
        struct Out
        {
            uint32_t seq = 0;
            uint8_t type = 0;
            uint64_t sentAt = 0;  // 0 = not sent yet
            std::vector<uint8_t> payload;
        };
        struct In
        {
            uint8_t type = 0;
            std::vector<uint8_t> payload;
        };

        uint32_t generation_ = 0;        // ours, sent in every datagram; 0 = chosen at the first use
        uint32_t peerGeneration_ = 0;    // the peer's, as last seen; 0 = none yet
        uint32_t nextSeq_ = 1;           // our next message
        uint32_t expected_ = 1;          // the peer's next message we deliver
        bool ackOwed_ = false;
        std::deque<Out> outgoing_;       // unacknowledged, in order
        std::map<uint32_t, In> pending_; // received ahead of expected_
    };
}

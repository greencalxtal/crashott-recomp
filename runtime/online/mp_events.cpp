#include "mp_events.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace mp::events
{
    namespace
    {
        constexpr size_t HEADER_SIZE = 20;          // magic, slot, count, zero, sender gen, peer gen, ack
        constexpr size_t MESSAGE_HEADER_SIZE = 8;   // seq, type, zero, length
        constexpr size_t MAX_IN_FLIGHT = 64;        // the oldest unacknowledged messages sent per Tick
        constexpr uint32_t RECEIVE_WINDOW = 1024;   // how far past expected_ a message is kept

        void Put32(std::vector<uint8_t>& out, uint32_t v)
        {
            for (int shift = 24; shift >= 0; shift -= 8)
                out.push_back(uint8_t(v >> shift));
        }

        uint32_t Get32(const uint8_t* p)
        {
            return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
        }

        // A nonzero generation that differs from 'previous'. Seeded from the steady clock; the counter
        // makes two calls in the same clock tick differ too.
        uint32_t NewGeneration(uint32_t previous)
        {
            static uint64_t counter = 0;
            uint64_t x = uint64_t(std::chrono::steady_clock::now().time_since_epoch().count());
            x += (++counter) * 0x9E3779B97F4A7C15ull;
            x += 0x9E3779B97F4A7C15ull;  // splitmix64 finalizer
            x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
            x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
            x ^= x >> 31;
            uint32_t g = uint32_t(x);
            while (g == 0 || g == previous)
                ++g;
            return g;
        }
    }

    bool IsPacket(const uint8_t* data, size_t size)
    {
        return data != nullptr && size >= HEADER_SIZE && Get32(data) == MAGIC;
    }

    uint8_t SenderSlot(const uint8_t* data, size_t size)
    {
        return IsPacket(data, size) ? data[4] : 0;
    }

    bool Stream::Send(uint8_t type, const void* payload, size_t size)
    {
        if (size > MAX_PAYLOAD || (size > 0 && payload == nullptr))
            return false;
        if (generation_ == 0)
            generation_ = NewGeneration(0);

        Out message;
        message.seq = nextSeq_++;
        message.type = type;
        if (size > 0)
        {
            const auto* bytes = static_cast<const uint8_t*>(payload);
            message.payload.assign(bytes, bytes + size);
        }
        outgoing_.push_back(std::move(message));
        return true;
    }

    void Stream::Tick(uint64_t nowMs, uint8_t mySlot, const SendFn& send)
    {
        if (generation_ == 0)
            generation_ = NewGeneration(0);
        if (nowMs == 0)
            nowMs = 1;  // sentAt == 0 means "not sent yet"

        std::vector<uint8_t> body;  // messages of the datagram being built
        uint8_t count = 0;
        bool sent = false;

        auto flush = [&]()
        {
            std::vector<uint8_t> datagram;
            datagram.reserve(HEADER_SIZE + body.size());
            Put32(datagram, MAGIC);
            datagram.push_back(mySlot);
            datagram.push_back(count);
            datagram.push_back(0);
            datagram.push_back(0);
            Put32(datagram, generation_);
            Put32(datagram, peerGeneration_);
            Put32(datagram, expected_ - 1);  // highest sequence delivered in order from the peer
            datagram.insert(datagram.end(), body.begin(), body.end());
            send(datagram.data(), datagram.size());
            body.clear();
            count = 0;
            sent = true;
        };

        const size_t inFlight = std::min(outgoing_.size(), MAX_IN_FLIGHT);
        for (size_t i = 0; i < inFlight; ++i)
        {
            Out& message = outgoing_[i];
            const bool due = message.sentAt == 0 || nowMs - message.sentAt >= RESEND_MS;
            if (!due)
                continue;

            const size_t need = MESSAGE_HEADER_SIZE + message.payload.size();
            if (count > 0 && (count == 255 || HEADER_SIZE + body.size() + need > MAX_DATAGRAM))
                flush();

            Put32(body, message.seq);
            body.push_back(message.type);
            body.push_back(0);
            body.push_back(uint8_t(message.payload.size() >> 8));
            body.push_back(uint8_t(message.payload.size()));
            body.insert(body.end(), message.payload.begin(), message.payload.end());
            ++count;
            message.sentAt = nowMs;
        }
        if (count > 0)
            flush();
        if (!sent && ackOwed_)
            flush();  // bare ack: a datagram with count 0
        if (sent)
            ackOwed_ = false;
    }

    void Stream::Receive(const uint8_t* data, size_t size, const Deliver& deliver)
    {
        if (!IsPacket(data, size))
            return;
        if (generation_ == 0)
            generation_ = NewGeneration(0);

        const uint32_t senderGeneration = Get32(data + 8);
        const uint32_t peerView = Get32(data + 12);  // the sender's peer generation: our generation as it sees it
        const uint32_t ack = Get32(data + 16);
        const size_t count = data[5];
        if (senderGeneration == 0)
            return;

        // Parse everything first: a malformed datagram is ignored as a whole.
        struct Parsed
        {
            uint32_t seq;
            uint8_t type;
            const uint8_t* payload;
            size_t length;
        };
        std::vector<Parsed> messages;
        size_t pos = HEADER_SIZE;
        for (size_t i = 0; i < count; ++i)
        {
            if (size - pos < MESSAGE_HEADER_SIZE)
                return;
            const size_t length = (size_t(data[pos + 6]) << 8) | data[pos + 7];
            const uint32_t seq = Get32(data + pos);
            const uint8_t type = data[pos + 4];
            pos += MESSAGE_HEADER_SIZE;
            if (length > MAX_PAYLOAD || length > size - pos)
                return;
            messages.push_back({seq, type, data + pos, length});
            pos += length;
        }
        if (pos != size)
            return;

        // The peer does not know our current generation: its datagram is not for this stream state.
        // Answer, so that it learns the generation (a bare ack from us carries peerView 0 after a Reset).
        if (peerView != 0 && peerView != generation_)
        {
            ackOwed_ = true;
            return;
        }

        if (senderGeneration != peerGeneration_)
        {
            if (peerGeneration_ != 0 && peerView != 0)
                return;  // an older datagram of a peer generation we already left: ignore
            if (peerGeneration_ != 0)
            {
                // The peer restarted and has no record of our stream: it expects our messages from 1.
                // Renumber what is queued. Our generation stays: the peer needs no reset from us, and
                // changing it here would make the peer renumber in turn (an endless exchange).
                expected_ = 1;
                pending_.clear();
                uint32_t seq = 1;
                for (Out& message : outgoing_)
                {
                    message.seq = seq++;
                    message.sentAt = 0;
                }
                nextSeq_ = seq;
            }
            peerGeneration_ = senderGeneration;  // first contact, or the restart above
        }

        if (peerView == generation_)
        {
            while (!outgoing_.empty() && outgoing_.front().seq <= ack)
                outgoing_.pop_front();
        }

        for (const Parsed& m : messages)
        {
            if (m.seq < expected_)
            {
                ackOwed_ = true;  // already delivered: the peer missed our ack
                continue;
            }
            if (uint64_t(m.seq) >= uint64_t(expected_) + RECEIVE_WINDOW)
                continue;
            pending_.try_emplace(m.seq, In{m.type, std::vector<uint8_t>(m.payload, m.payload + m.length)});
        }

        // Deliver in order. The deliver callback may call Send() on this stream: that only touches outgoing_.
        for (;;)
        {
            auto it = pending_.find(expected_);
            if (it == pending_.end())
                break;
            In message = std::move(it->second);
            pending_.erase(it);
            ++expected_;
            ackOwed_ = true;
            if (deliver)
                deliver(message.type, message.payload.data(), message.payload.size());
        }
    }

    void Stream::Reset()
    {
        generation_ = NewGeneration(generation_);
        peerGeneration_ = 0;
        nextSeq_ = 1;
        expected_ = 1;
        ackOwed_ = false;
        outgoing_.clear();
        pending_.clear();
    }
}

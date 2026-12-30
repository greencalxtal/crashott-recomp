#include "mp_channel.h"

#include <algorithm>
#include <cstring>

namespace mp::channel
{
    void Put16(std::vector<uint8_t>& out, uint16_t v)
    {
        out.push_back(uint8_t(v >> 8));
        out.push_back(uint8_t(v));
    }

    void Put32(std::vector<uint8_t>& out, uint32_t v)
    {
        out.push_back(uint8_t(v >> 24));
        out.push_back(uint8_t(v >> 16));
        out.push_back(uint8_t(v >> 8));
        out.push_back(uint8_t(v));
    }

    void Put32(uint8_t* p, uint32_t v)
    {
        p[0] = uint8_t(v >> 24);
        p[1] = uint8_t(v >> 16);
        p[2] = uint8_t(v >> 8);
        p[3] = uint8_t(v);
    }

    void PutF(std::vector<uint8_t>& out, float f)
    {
        uint32_t bits;
        memcpy(&bits, &f, 4);
        Put32(out, bits);
    }

    uint16_t Get16(const uint8_t* p) { return uint16_t((p[0] << 8) | p[1]); }

    uint32_t Get32(const uint8_t* p)
    {
        return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
    }

    float GetF(const uint8_t* p)
    {
        uint32_t bits = Get32(p);
        float f;
        memcpy(&f, &bits, 4);
        return f;
    }

    bool Encode(const Header& h, const void* payload, size_t size, std::vector<uint8_t>& out)
    {
        if (HEADER_SIZE + size > MAX_PACKET)
            return false;
        out.clear();
        out.reserve(HEADER_SIZE + size);
        Put32(out, h.magic);
        out.push_back(h.version);
        out.push_back(uint8_t(h.channel));
        out.push_back(uint8_t(h.msg));
        out.push_back(h.slot);
        Put32(out, h.seq);
        Put32(out, h.ack);
        Put32(out, h.ackBits);
        Put32(out, h.tick);
        if (size && payload)
        {
            const auto* bytes = static_cast<const uint8_t*>(payload);
            out.insert(out.end(), bytes, bytes + size);
        }
        return true;
    }

    bool Decode(const uint8_t* data, size_t size, Header& h, const uint8_t*& payload, size_t& payloadSize)
    {
        if (!data || size < HEADER_SIZE)
            return false;
        h.magic = Get32(data);
        if (h.magic != PROTOCOL)
            return false;
        h.version = data[4];
        h.channel = static_cast<mp::proto::Channel>(data[5]);
        h.msg = static_cast<mp::proto::Msg>(data[6]);
        h.slot = data[7];
        h.seq = Get32(data + 8);
        h.ack = Get32(data + 12);
        h.ackBits = Get32(data + 16);
        h.tick = Get32(data + 20);
        payload = data + HEADER_SIZE;
        payloadSize = size - HEADER_SIZE;
        return h.version == VERSION;
    }

    std::vector<uint8_t> Peer::Build(mp::proto::Channel channel, mp::proto::Msg msg, uint8_t slot, uint32_t tick,
                                     const void* payload, size_t size, uint64_t nowMs)
    {
        Header h;
        h.channel = channel;
        h.msg = msg;
        h.slot = slot;
        h.seq = NextSeq();
        h.ack = remoteSeq;
        h.ackBits = ackBits;
        h.tick = tick;

        std::vector<uint8_t> wire;
        if (!Encode(h, payload, size, wire))
            return {};

        sent++;
        if (channel == mp::proto::Channel::Reliable)
        {
            Pending p;
            p.seq = h.seq;
            p.nextSendMs = nowMs + RESEND_MS;
            p.bytes = wire;
            if (reliable.size() >= RESEND_LIMIT)
                reliable.pop_front();
            reliable.push_back(std::move(p));
        }
        return wire;
    }

    bool Peer::IsDuplicateReliable(const Header& h) const
    {
        if (h.channel != mp::proto::Channel::Reliable)
            return false;
        if (!hasRemote)
            return false;
        if (h.seq == remoteSeq)
            return true;
        if (h.seq > remoteSeq)
            return false;
        uint32_t delta = remoteSeq - h.seq;
        if (delta > 32)
            return true; // too old to track precisely, treat as duplicate/stale
        return (ackBits & (1u << (delta - 1))) != 0;
    }

    bool Peer::Accept(const Header& h)
    {
        received++;

        // Process acks for our outgoing reliable packets.
        if (h.ack != 0 || hasRemote)
        {
            auto ackedSeq = [&](uint32_t seq) {
                auto it = std::find_if(reliable.begin(), reliable.end(), [seq](const Pending& p) { return p.seq == seq; });
                if (it != reliable.end())
                {
                    reliable.erase(it);
                    acked++;
                }
            };
            if (h.ack != 0)
            {
                ackedSeq(h.ack);
                for (int i = 0; i < 32; ++i)
                    if (h.ackBits & (1u << i))
                        ackedSeq(h.ack - 1 - uint32_t(i));
            }
        }

        if (!hasRemote)
        {
            remoteSeq = h.seq;
            ackBits = 0;
            hasRemote = true;
            return true;
        }

        if (h.seq == remoteSeq)
        {
            staleRun = 0;
            duplicates++;
            return false; // duplicate: ack already processed above, drop payload
        }

        if (h.seq > remoteSeq)
        {
            staleRun = 0;
            uint32_t shift = h.seq - remoteSeq;
            if (shift >= 32)
                ackBits = 0;
            else
            {
                ackBits <<= shift;
                ackBits |= 1u << (shift - 1);
            }
            remoteSeq = h.seq;
            return true;
        }

        // Older than remoteSeq.
        uint32_t delta = remoteSeq - h.seq;
        if (delta > 32)
        {
            if (++staleRun < RESTART_RUN)
            {
                droppedStale++;
                return false;
            }
            // The other end counts from 1 again (a new session on this link): its numbering is taken from here.
            staleRun = 0;
            remoteSeq = h.seq;
            ackBits = 0;
            return true;
        }
        staleRun = 0;
        uint32_t bit = 1u << (delta - 1);
        if (ackBits & bit)
        {
            duplicates++;
            return false;
        }
        ackBits |= bit;
        // Old but not-seen-before reliable payload may still matter; caller decides based on channel.
        return true;
    }

    void Peer::CollectResends(uint64_t nowMs, std::vector<std::vector<uint8_t>>& out)
    {
        for (auto& p : reliable)
        {
            if (nowMs < p.nextSendMs)
                continue;
            // Refresh ack/ackBits in the header bytes before resending.
            if (p.bytes.size() >= HEADER_SIZE)
            {
                Put32(p.bytes.data() + 12, remoteSeq);  // ack
                Put32(p.bytes.data() + 16, ackBits);    // ackBits
            }
            out.push_back(p.bytes);
            p.nextSendMs = nowMs + RESEND_MS;
            resent++;
        }
    }
}

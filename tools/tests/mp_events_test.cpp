// Standalone test for runtime/online/mp_events.h. No framework: one line per case, exit code 1 on any failure.
// Build (from the repository root), then run the binary:
//   g++ -std=c++20 -Wall -Wextra -g -fsanitize=address,undefined runtime/online/mp_events.cpp
//       tools/tests/mp_events_test.cpp -Iruntime/online -o <out>

#include "mp_events.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

using mp::events::MAX_DATAGRAM;
using mp::events::MAX_PAYLOAD;
using mp::events::Stream;

namespace
{
    int g_failures = 0;

    void Report(const char* name, bool ok, const std::string& detail)
    {
        if (!ok)
            ++g_failures;
        std::printf("%s  %s%s%s\n", ok ? "PASS" : "FAIL", name, detail.empty() ? "" : "  ", detail.c_str());
    }

    // Message ids: sender in the top byte, sequence in the low 24 bits. The payload carries the id and a
    // size and byte pattern derived from it, so the receiver can check each message is intact.
    uint32_t MakeId(int sender, uint32_t k) { return (uint32_t(sender) << 24) | k; }
    int SenderOf(uint32_t id) { return int(id >> 24); }

    size_t SizeOf(uint32_t id)
    {
        uint32_t h = id * 2654435761u;
        h ^= h >> 15;
        if (h % 10 == 0)
            return MAX_PAYLOAD;  // one message in ten is the largest possible
        return 4 + (h / 10) % (MAX_PAYLOAD - 4 + 1);
    }

    std::vector<uint8_t> MakePayload(uint32_t id)
    {
        std::vector<uint8_t> out(SizeOf(id), 0);
        for (int i = 0; i < 4; ++i)
            out[i] = uint8_t(id >> (24 - 8 * i));
        for (size_t i = 4; i < out.size(); ++i)
            out[i] = uint8_t(id * 7 + i * 13);
        return out;
    }

    // Returns the id if the payload is intact, or 0xFFFFFFFF if not.
    uint32_t CheckPayload(const uint8_t* p, size_t n)
    {
        if (n < 4)
            return 0xFFFFFFFFu;
        const uint32_t id = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
        if (n != SizeOf(id))
            return 0xFFFFFFFFu;
        for (size_t i = 4; i < n; ++i)
            if (p[i] != uint8_t(id * 7 + i * 13))
                return 0xFFFFFFFFu;
        return id;
    }

    // Two streams joined by a lossy link. Node 0 is sender 1, node 1 is sender 2.
    class World
    {
    public:
        explicit World(uint32_t seed) : rng_(seed) {}

        Stream stream[2];
        std::vector<uint32_t> got[2];  // ids delivered at each node, in delivery order
        size_t badPayloads = 0;
        size_t datagrams = 0;          // datagrams handed to the link
        size_t maxDatagram = 0;
        uint64_t now = 1000;

        // Advances the clock by 10 ms: delivers what is due, then lets both nodes send.
        void Step()
        {
            now += 10;
            for (;;)
            {
                size_t best = queue_.size();
                for (size_t i = 0; i < queue_.size(); ++i)
                    if (queue_[i].at <= now && (best == queue_.size() || queue_[i].at < queue_[best].at))
                        best = i;
                if (best == queue_.size())
                    break;
                Packet p = std::move(queue_[best]);
                queue_.erase(queue_.begin() + static_cast<std::ptrdiff_t>(best));
                const int to = p.to;
                stream[to].Receive(p.bytes.data(), p.bytes.size(),
                                   [this, to](uint8_t type, const uint8_t* data, size_t size)
                                   {
                                       const uint32_t id = CheckPayload(data, size);
                                       if (type != 1 || id == 0xFFFFFFFFu || SenderOf(id) != 2 - to)
                                           ++badPayloads;
                                       got[to].push_back(id);
                                   });
            }
            for (int i = 0; i < 2; ++i)
                stream[i].Tick(now, uint8_t(i + 1), [this, i](const uint8_t* d, size_t n) { Transmit(i, d, n); });
        }

        bool Done(size_t expect0, size_t expect1) const
        {
            return got[0].size() >= expect0 && got[1].size() >= expect1 && stream[0].Unacked() == 0 &&
                   stream[1].Unacked() == 0;
        }

    private:
        struct Packet
        {
            uint64_t at;
            int to;
            std::vector<uint8_t> bytes;
        };

        void Transmit(int from, const uint8_t* data, size_t size)
        {
            ++datagrams;
            maxDatagram = std::max(maxDatagram, size);
            if (Uniform() < 0.30)
                return;  // lost
            const int copies = Uniform() < 0.10 ? 2 : 1;  // duplicated
            for (int c = 0; c < copies; ++c)
                queue_.push_back({now + rng_() % 201, 1 - from, std::vector<uint8_t>(data, data + size)});  // 0-200 ms
        }

        double Uniform() { return std::uniform_real_distribution<double>(0.0, 1.0)(rng_); }

        std::mt19937 rng_;
        std::vector<Packet> queue_;
    };

    // Queues k in [from, to) from one sender.
    void SendRange(World& w, int sender, uint32_t from, uint32_t to)
    {
        for (uint32_t k = from; k < to; ++k)
        {
            const uint32_t id = MakeId(sender, k);
            const auto payload = MakePayload(id);
            if (!w.stream[sender - 1].Send(1, payload.data(), payload.size()))
                std::printf("  internal: Send refused id %u\n", id);
        }
    }

    // Deliveries of `sender` at got[from..] with sequence >= firstK must be exactly firstK .. firstK+count-1,
    // in order, each once. Older sequences (pre-restart traffic the peer had not yet acknowledged) may appear
    // before them and are not checked.
    bool ExpectSequence(const std::vector<uint32_t>& got, size_t from, int sender, uint32_t firstK, uint32_t count,
                        std::string& why)
    {
        uint32_t want = firstK;
        for (size_t i = from; i < got.size(); ++i)
        {
            if (SenderOf(got[i]) != sender)
                continue;
            const uint32_t k = got[i] & 0xFFFFFFu;
            if (k < firstK)
                continue;
            if (k != want)
            {
                why = "expected " + std::to_string(want) + ", got " + std::to_string(k);
                return false;
            }
            ++want;
        }
        if (want != firstK + count)
        {
            why = "delivered " + std::to_string(want - firstK) + " of " + std::to_string(count);
            return false;
        }
        return true;
    }

    // (a) 2000 messages each way, sizes up to MAX_PAYLOAD, 30% loss, 10% duplication, 0-200 ms reordering.
    // (b) no datagram longer than MAX_DATAGRAM.
    // (c) after the traffic, Unacked() is 0 on both sides and nothing more is sent.
    void CaseDelivery(uint32_t seed)
    {
        World w(seed);
        SendRange(w, 1, 0, 2000);
        SendRange(w, 2, 0, 2000);
        size_t steps = 0;
        while (!w.Done(2000, 2000) && steps < 200000)
        {
            w.Step();
            ++steps;
        }
        const std::string tag = " (seed " + std::to_string(seed) + ")";

        bool ok = w.got[0].size() == 2000 && w.got[1].size() == 2000 && w.badPayloads == 0;
        for (uint32_t k = 0; ok && k < 2000; ++k)
            ok = w.got[1][k] == MakeId(1, k) && w.got[0][k] == MakeId(2, k);
        Report(("a: 2000 messages each way, once, in order, intact" + tag).c_str(), ok,
               ok ? "" : "delivered " + std::to_string(w.got[0].size()) + " and " + std::to_string(w.got[1].size()) +
                             " after " + std::to_string(steps) + " steps, bad " + std::to_string(w.badPayloads));

        Report(("b: datagram <= MAX_DATAGRAM" + tag).c_str(), w.maxDatagram <= MAX_DATAGRAM,
               "largest " + std::to_string(w.maxDatagram));

        // Quiet period: let late duplicates settle, then nothing may be sent for two seconds.
        for (int i = 0; i < 100; ++i)
            w.Step();
        const size_t before = w.datagrams;
        for (int i = 0; i < 200; ++i)
            w.Step();
        const size_t sent = w.datagrams - before;
        const bool quiet = w.stream[0].Unacked() == 0 && w.stream[1].Unacked() == 0 && sent == 0;
        Report(("c: Unacked()==0 on both, datagrams stop" + tag).c_str(), quiet,
               "unacked " + std::to_string(w.stream[0].Unacked()) + "/" + std::to_string(w.stream[1].Unacked()) +
                   ", datagrams in 2 s of silence " + std::to_string(sent));
    }

    // (d) One side is Reset mid-traffic (a restarted client). Afterwards both sides send more, and each side
    // must receive the other's post-reset messages exactly once and in order; everything must converge.
    void CaseRestart(uint32_t seed, int resetNode)
    {
        World w(seed);
        SendRange(w, 1, 0, 400);
        SendRange(w, 2, 0, 400);
        for (int i = 0; i < 80; ++i)
            w.Step();

        const int other = 1 - resetNode;
        const size_t mark[2] = {w.got[0].size(), w.got[1].size()};
        w.stream[resetNode].Reset();
        SendRange(w, 1, 400, 800);
        SendRange(w, 2, 400, 800);

        size_t steps = 0;
        while (steps < 200000 && !(w.stream[0].Unacked() == 0 && w.stream[1].Unacked() == 0 &&
                                   w.got[0].size() > mark[0] && w.got[1].size() > mark[1] &&
                                   w.got[other].size() >= mark[other]))
        {
            w.Step();
            ++steps;
        }
        // Give the last acks time to flow, then check the post-reset deliveries.
        for (int i = 0; i < 100; ++i)
            w.Step();

        std::string why0, why1;
        const bool ok0 = ExpectSequence(w.got[0], mark[0], 2, 400, 400, why0);
        const bool ok1 = ExpectSequence(w.got[1], mark[1], 1, 400, 400, why1);
        const bool conv = w.stream[0].Unacked() == 0 && w.stream[1].Unacked() == 0;
        const std::string name = "d: Reset of node " + std::to_string(resetNode + 1) + " mid-traffic (seed " +
                                 std::to_string(seed) + ")";
        std::string detail;
        if (!ok0)
            detail += "node1 receives: " + why0 + "; ";
        if (!ok1)
            detail += "node2 receives: " + why1 + "; ";
        if (!conv)
            detail += "unacked " + std::to_string(w.stream[0].Unacked()) + "/" + std::to_string(w.stream[1].Unacked()) +
                      " after " + std::to_string(steps) + " steps; ";
        if (w.badPayloads)
            detail += "bad payloads " + std::to_string(w.badPayloads) + "; ";
        Report(name.c_str(), ok0 && ok1 && conv && w.badPayloads == 0, detail);
    }

    // (e) Send refuses payloads longer than MAX_PAYLOAD and accepts exactly MAX_PAYLOAD.
    void CaseOversize()
    {
        Stream s;
        std::vector<uint8_t> buf(MAX_PAYLOAD + 1, 7);
        const bool refused = !s.Send(1, buf.data(), MAX_PAYLOAD + 1);
        const bool accepted = s.Send(1, buf.data(), MAX_PAYLOAD);
        const bool queued = s.Unacked() == 1;
        Report("e: oversize Send refused, MAX_PAYLOAD accepted", refused && accepted && queued,
               "refused " + std::to_string(refused) + ", accepted " + std::to_string(accepted));
    }

    // (f) Garbage and corrupted datagrams must not crash or deliver anything malformed.
    void CaseGarbage()
    {
        std::mt19937 rng(4242);
        size_t delivered = 0;
        auto sink = [&delivered](uint8_t, const uint8_t*, size_t) { ++delivered; };

        Stream s;
        std::vector<uint8_t> buf;
        for (int i = 0; i < 20000; ++i)
        {
            const size_t n = rng() % 1200;
            buf.resize(n);
            for (auto& b : buf)
                b = uint8_t(rng());
            if (n >= 4 && rng() % 2 == 0)
            {
                buf[0] = 0x43;
                buf[1] = 0x4D;
                buf[2] = 0x45;
                buf[3] = 0x31;  // MAGIC, so the header and message parsing runs
            }
            s.Receive(buf.data(), n, sink);
        }

        // Real datagrams with random byte flips and truncation.
        Stream peer;
        for (uint32_t k = 0; k < 50; ++k)
        {
            const auto payload = MakePayload(MakeId(2, k));
            peer.Send(1, payload.data(), payload.size());
        }
        std::vector<std::vector<uint8_t>> captured;
        peer.Tick(1000, 2, [&captured](const uint8_t* d, size_t n) { captured.emplace_back(d, d + n); });
        for (int i = 0; i < 20000 && !captured.empty(); ++i)
        {
            std::vector<uint8_t> dg = captured[rng() % captured.size()];
            const int mode = int(rng() % 3);
            if (mode == 0)
                dg.resize(rng() % (dg.size() + 1));
            else if (mode == 1)
                dg[rng() % dg.size()] ^= uint8_t(1 + rng() % 255);
            else
                for (int f = 0; f < 4; ++f)
                    dg[rng() % dg.size()] = uint8_t(rng());
            s.Receive(dg.data(), dg.size(), sink);
        }
        Report("f: garbage and corrupted datagrams do not crash", true,
               "delivered " + std::to_string(delivered) + " (any value is acceptable)");
    }

    // (g) Deliver may call Send() on the same stream.
    void CaseReentrantSend()
    {
        Stream a;
        Stream b;
        const char text[] = "hello";
        a.Send(1, text, 5);
        std::vector<std::vector<uint8_t>> captured;
        a.Tick(1000, 1, [&captured](const uint8_t* d, size_t n) { captured.emplace_back(d, d + n); });
        int delivered = 0;
        bool ok = !captured.empty();
        if (ok)
            b.Receive(captured[0].data(), captured[0].size(),
                      [&](uint8_t, const uint8_t* p, size_t n)
                      {
                          ++delivered;
                          ok = ok && b.Send(2, p, n);
                      });
        size_t sentByB = 0;
        b.Tick(1001, 2, [&sentByB](const uint8_t*, size_t) { ++sentByB; });
        ok = ok && delivered == 1 && b.Unacked() == 1 && sentByB == 1;
        Report("g: Send from inside deliver", ok,
               "delivered " + std::to_string(delivered) + ", unacked " + std::to_string(b.Unacked()));
    }
}

int main()
{
    CaseDelivery(1);
    CaseDelivery(2);
    CaseRestart(11, 0);  // node 1 restarts
    CaseRestart(12, 1);  // node 2 restarts
    CaseRestart(13, 0);
    CaseRestart(14, 1);
    CaseOversize();
    CaseGarbage();
    CaseReentrantSend();

    std::printf("%s (%d failure(s))\n", g_failures == 0 ? "ALL PASSED" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}

#include "mp_movers.h"
#include "mp.h"
#include "../diagnostics.h"
#include "../kernel/memory.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

// CPathFollowingBehaviour's move message: r4 = the actor, r5 = a guest vector (3 f32) the piece moves by; it sends
// kind 1 with that vector to the actor (its speed is a constant there). Not this = r3: that is overwritten.
PPC_EXTERN_FUNC(sub_82129D98);

namespace
{
    // Offsets in the behaviour (this): the mode 1..6 (176), started (180, its byte), order (184), the words (188..212),
    // the fields (224..240). The index of the step is fields[4] (+240), an int with sign.
    constexpr uint32_t MODE = 176, STARTED = 180, ORDER = 184, WORDS = 188, FIELDS = 224;
    constexpr uint32_t WORDS_N = 7, FIELDS_N = 5;
    constexpr uint32_t INDEX_FIELD = 4;
    constexpr uint64_t HOLD_MS = 1000;     // a record older than this (its age included) is not used
    constexpr uint64_t SEND_MS = 500;
    constexpr uint64_t FRESH_MS = 100;     // host: a piece read longer ago than this is not sent
    constexpr uint32_t MISSES = 3;         // client: this many steps on another index or mode: the host's state is copied
    constexpr float MAX_OWED = 1.0f;       // seconds of clock the client may correct (or owe) at once
    constexpr float FAR_PLACE = 0.5f;      // client: the first match copies the host's state if the piece is this far off
    // u64 name, u32 mode, u8 started, u32 order, 7 u32 words, 5 u32 fields, 3 f32 place, u32 age, f32 elapsed, u8 valid.
    constexpr size_t RECORD = 8 + 4 + 1 + 4 + WORDS_N * 4 + FIELDS_N * 4 + 3 * 4 + 4 + 4 + 1;  // 86
    constexpr uint32_t PER_EVENT = 10;
    static_assert(5 + PER_EVENT * RECORD <= 900, "a movers event must fit in one message (900 bytes)");

    struct Record
    {
        uint32_t mode = 0, order = 0;
        bool started = false;
        uint32_t words[WORDS_N]{}, fields[FIELDS_N]{};
        float pos[3]{};
        float elapsed = 0;   // the clock's: seconds since this index and mode began (see After)
        bool valid = false;  // the clock's: elapsed counts from a change of index or mode (not from the first step)
        uint64_t at = 0;     // host: when it was read; client: when the event came
        uint32_t age = 0;    // client: the host's age of it when it was sent (ms)
        bool fresh = false;  // client: not compared yet (local, not sent)
    };

    struct Entry
    {
        uint32_t level = 0;
        Record r;
    };

    // One machine's clock for a piece: the time it has spent on its current (index, mode) pair. The step is the game's
    // time step, read in Before and corrected by the client toward the host's clock.
    struct Clock
    {
        uint32_t index = 0, mode = 0;
        float elapsed = 0;
        bool seen = false, valid = false;
        float owed = 0;      // client: seconds still to correct (positive: this machine is behind and speeds up)
        int misses = 0;      // client: steps in a row on another index, mode or order than the host's
        bool synced = false; // client: this piece has been matched with a record of the host that had a valid clock
        float dt = 0;        // the game's time step of this update
    };

    std::unordered_map<uint64_t, Entry> g_host;   // host: each piece of this level, as last read
    std::unordered_map<uint64_t, Entry> g_got;    // client: the host's, as last sent
    std::unordered_map<uint64_t, Clock> g_clock;  // both: the clock of each piece
    uint64_t g_lastSend = 0;

    bool GuestPointer(uint32_t p) { return (p >= 0x40000000 && p < 0x7F000000) || (p >= 0xA0000000 && p < 0xC0000000); }

    float LoadF(uint32_t guest)
    {
        uint32_t bits = LoadBE32(guest);
        float f;
        memcpy(&f, &bits, 4);
        return f;
    }

    void StoreF(uint32_t guest, float f)
    {
        uint32_t bits;
        memcpy(&bits, &f, 4);
        StoreBE32(guest, bits);
    }

    void Put32(uint8_t* p, uint32_t v)
    {
        for (int i = 0; i < 4; ++i)
            p[i] = uint8_t(v >> (24 - i * 8));
    }

    uint32_t Get32(const uint8_t* p)
    {
        return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
    }

    void PutF(uint8_t* p, float f)
    {
        uint32_t bits;
        memcpy(&bits, &f, 4);
        Put32(p, bits);
    }

    float GetF(const uint8_t* p)
    {
        uint32_t bits = Get32(p);
        float f;
        memcpy(&f, &bits, 4);
        return f;
    }

    void PutRecord(uint8_t* p, uint64_t name, const Record& r, uint32_t age)
    {
        Put32(p, uint32_t(name >> 32));
        Put32(p + 4, uint32_t(name));
        Put32(p + 8, r.mode);
        p[12] = r.started ? 1 : 0;
        Put32(p + 13, r.order);
        for (uint32_t i = 0; i < WORDS_N; ++i)
            Put32(p + 17 + i * 4, r.words[i]);
        for (uint32_t i = 0; i < FIELDS_N; ++i)
            Put32(p + 45 + i * 4, r.fields[i]);
        for (int c = 0; c < 3; ++c)
            PutF(p + 65 + c * 4, r.pos[c]);
        Put32(p + 77, age);
        PutF(p + 81, r.elapsed);
        p[85] = r.valid ? 1 : 0;
    }

    void GetRecord(const uint8_t* p, uint64_t& name, Record& r)
    {
        name = uint64_t(Get32(p)) << 32 | Get32(p + 4);
        r.mode = Get32(p + 8);
        r.started = p[12] != 0;
        r.order = Get32(p + 13);
        for (uint32_t i = 0; i < WORDS_N; ++i)
            r.words[i] = Get32(p + 17 + i * 4);
        for (uint32_t i = 0; i < FIELDS_N; ++i)
            r.fields[i] = Get32(p + 45 + i * 4);
        for (int c = 0; c < 3; ++c)
            r.pos[c] = GetF(p + 65 + c * 4);
        r.age = Get32(p + 77);
        r.elapsed = GetF(p + 81);
        r.valid = p[85] != 0;
    }

    // The piece as it is here now. False if its actor has no place (the record would be of nothing).
    bool Own(uint32_t self, uint32_t actor, Record& r)
    {
        uint32_t xf = LoadBE32(actor + 44);
        if (!GuestPointer(xf))
            return false;
        r.mode = LoadBE32(self + MODE);
        r.started = g_memory.Translate(self + STARTED)[0] != 0;
        r.order = LoadBE32(self + ORDER);
        for (uint32_t i = 0; i < WORDS_N; ++i)
            r.words[i] = LoadBE32(self + WORDS + i * 4);
        for (uint32_t i = 0; i < FIELDS_N; ++i)
            r.fields[i] = LoadBE32(self + FIELDS + i * 4);
        for (int c = 0; c < 3; ++c)
            r.pos[c] = LoadF(xf + 48 + c * 4);
        return true;
    }

    // The host's state of the piece is put on this one; then the piece goes to the host's place (by its own move
    // message, not by writing its transform: the platforms under a player would stop there). The clock takes the host's.
    void Adopt(PPCContext& ctx, uint8_t* base, uint64_t name, uint32_t self, uint32_t actor, const Record& host,
               const Record& own, Clock& clock, float error, uint64_t ageMs, const char* why)
    {
        StoreBE32(self + MODE, host.mode);
        StoreBE32(self + ORDER, host.order);
        uint8_t* started = g_memory.Translate(self + STARTED);
        started[0] = host.started ? 1 : 0;
        for (uint32_t i = 0; i < WORDS_N; ++i)
            StoreBE32(self + WORDS + i * 4, host.words[i]);
        for (uint32_t i = 0; i < FIELDS_N; ++i)
            StoreBE32(self + FIELDS + i * 4, host.fields[i]);
        static uint32_t vec = GuestAlloc(16);
        if (vec)
        {
            for (int c = 0; c < 3; ++c)
                StoreF(vec + c * 4, host.pos[c] - own.pos[c]);
            PPCContext call = ctx;
            call.r4.u64 = actor;
            call.r5.u64 = vec;
            sub_82129D98(call, base);
        }
        if (mp::Trace())
            Log("[mp][mover] %016llX corrected: index %d -> %d, order %u -> %u, mode %u -> %u, error %.2f s (%s), "
                "move (%.1f, %.1f, %.1f)",
                (unsigned long long)name, int(own.fields[INDEX_FIELD]), int(host.fields[INDEX_FIELD]),
                unsigned(own.order), unsigned(host.order), unsigned(own.mode), unsigned(host.mode), double(error), why,
                host.pos[0] - own.pos[0], host.pos[1] - own.pos[1], host.pos[2] - own.pos[2]);
        clock.index = host.fields[INDEX_FIELD];
        clock.mode = host.mode;
        clock.elapsed = host.elapsed;
        clock.valid = host.valid;
        clock.seen = true;
        clock.synced = true;
        clock.misses = 0;
        clock.owed = std::min(float(ageMs) / 1000.0f, MAX_OWED);
    }

    // Client, before the step: compares the host's record (once) with this piece's clock and sets the owed correction.
    void Compare(PPCContext& ctx, uint8_t* base, const mp::movers::Link& link, uint64_t name, uint32_t self,
                 uint32_t actor, Clock& clock)
    {
        auto it = g_got.find(name);
        if (it == g_got.end() || it->second.level != link.level || !it->second.r.fresh)
            return;
        uint64_t ageMs = uint64_t(it->second.r.age) + (mp::NowMs() - it->second.r.at);
        if (ageMs >= HOLD_MS)
            return;
        Record own;
        if (!Own(self, actor, own))
            return;
        it->second.r.fresh = false;
        const Record host = it->second.r;
        float age = float(ageMs) / 1000.0f;
        // The same step of the path, and clocks that can be compared, are two things: a piece that never changes its
        // step has no valid clock, and it is not out of sync for that.
        bool same = own.fields[INDEX_FIELD] == host.fields[INDEX_FIELD] && own.mode == host.mode &&
                    own.order == host.order;
        if (!same)
        {
            clock.owed = 0;
            ++clock.misses;
            if (!clock.synced && host.valid)
                Adopt(ctx, base, name, self, actor, host, own, clock, 0, ageMs, "first");
            else if (clock.misses >= int(MISSES))
                Adopt(ctx, base, name, self, actor, host, own, clock, 0, ageMs, "misses");
            return;
        }
        clock.misses = 0;
        if (host.valid && clock.valid)
        {
            float err = host.elapsed + age - clock.elapsed;
            bool moving = host.mode >= 1 && host.mode <= 3;
            if (moving && std::fabs(err) > MAX_OWED)
                Adopt(ctx, base, name, self, actor, host, own, clock, err, ageMs, "error");
            else
            {
                clock.owed = moving ? err : 0;
                clock.synced = true;
            }
            return;
        }
        clock.owed = 0;
        if (!clock.synced && host.valid)
        {
            // Same step, but this clock has nothing to compare yet: a piece out of phase shows only by its place.
            float dx = host.pos[0] - own.pos[0], dy = host.pos[1] - own.pos[1], dz = host.pos[2] - own.pos[2];
            if (dx * dx + dy * dy + dz * dz > FAR_PLACE * FAR_PLACE)
                Adopt(ctx, base, name, self, actor, host, own, clock, 0, ageMs, "first");
            else
                clock.synced = true;
        }
    }
}

namespace mp::movers
{
    bool Enabled()
    {
        static const bool on = [] {
            const char* e = getenv("CRASH_MP_MOVERS");
            return !e || strcmp(e, "0");
        }();
        return on;
    }

    void Before(PPCContext& ctx, uint8_t* base, const Link& link, uint32_t self, uint32_t actor)
    {
        if (!Enabled() || (!link.host && !link.client) || !link.name || !GuestPointer(self) || !GuestPointer(actor))
            return;
        uint64_t name = link.name(actor);
        Clock& clock = g_clock[name];
        clock.dt = float(ctx.f1.f64);
        if (!link.client)
            return;
        Compare(ctx, base, link, name, self, actor, clock);
        // Always: the step moves toward the host's clock by at most half of itself.
        float dt = clock.dt;
        float limit = 0.5f * std::fabs(dt);
        float adj = std::clamp(clock.owed, -limit, limit);
        ctx.f1.f64 = dt + adj;
        clock.owed -= adj;
        clock.dt = dt + adj;
    }

    void After(uint8_t* base, const Link& link, uint32_t self, uint32_t actor)
    {
        (void)base;
        if (!Enabled() || (!link.host && !link.client) || !link.name || !GuestPointer(self) || !GuestPointer(actor))
            return;
        Record r;
        if (!Own(self, actor, r))
            return;
        uint64_t name = link.name(actor);
        Clock& clock = g_clock[name];
        uint32_t index = r.fields[INDEX_FIELD];
        if (!clock.seen)
        {
            clock.index = index;
            clock.mode = r.mode;
            clock.elapsed = 0;
            clock.seen = true;
            clock.valid = false;
        }
        else if (index != clock.index || r.mode != clock.mode)
        {
            clock.index = index;
            clock.mode = r.mode;
            clock.elapsed = 0;
            clock.valid = true;
        }
        else
            clock.elapsed += clock.dt;
        if (!link.host)
            return;
        r.elapsed = clock.elapsed;
        r.valid = clock.valid;
        r.at = mp::NowMs();
        Entry& e = g_host[name];
        e.level = link.level;
        e.r = r;
    }

    void Tick(const Link& link)
    {
        if (!Enabled() || !link.host)
            return;
        uint64_t now = mp::NowMs();
        std::erase_if(g_host, [&](const auto& e) { return e.second.level != link.level || now - e.second.r.at > HOLD_MS; });
        if (now - g_lastSend < SEND_MS)
            return;
        g_lastSend = now;
        if (g_host.empty() || !link.inPlay)
            return;
        std::vector<std::pair<uint64_t, const Entry*>> list;
        for (const auto& [name, e] : g_host)
            if (now - e.r.at <= FRESH_MS)
                list.push_back({ name, &e });
        if (list.empty())
            return;
        for (uint32_t slot = 1; slot < link.players && slot < mp::MAX_PLAYERS; ++slot)
        {
            if (slot == link.mySlot || !(link.inPlay & (1u << slot)))
                continue;
            for (size_t i = 0; i < list.size(); i += PER_EVENT)
            {
                size_t n = std::min<size_t>(PER_EVENT, list.size() - i);
                std::vector<uint8_t> data(5 + n * RECORD);
                Put32(data.data(), link.level);
                data[4] = uint8_t(n);
                for (size_t j = 0; j < n; ++j)
                {
                    const Entry* e = list[i + j].second;
                    PutRecord(data.data() + 5 + j * RECORD, list[i + j].first, e->r, uint32_t(now - e->r.at));
                }
                mp::net::SendEvent(slot, EVENT_MOVERS, data.data(), data.size());
            }
        }
    }

    void Receive(const uint8_t* data, size_t size)
    {
        if (!Enabled() || size < 5)
            return;
        uint32_t level = Get32(data);
        size_t n = data[4];
        if (size < 5 + n * RECORD)
            return;
        uint64_t now = mp::NowMs();
        for (size_t j = 0; j < n; ++j)
        {
            Entry e;
            e.level = level;
            uint64_t name = 0;
            GetRecord(data + 5 + j * RECORD, name, e.r);
            e.r.at = now;
            e.r.fresh = true;
            g_got[name] = e;
        }
    }

    void NewLevel(uint32_t level)
    {
        // The host's words may come before this machine loads the level (as the drops' do): only the others go.
        std::erase_if(g_got, [&](const auto& e) { return e.second.level != level; });
        std::erase_if(g_host, [&](const auto& e) { return e.second.level != level; });
        g_clock.clear();
    }

    void Reloaded()
    {
        g_host.clear();
        g_got.clear();
        g_clock.clear();
    }

    void SessionReset()
    {
        g_host.clear();
        g_got.clear();
        g_clock.clear();
        g_lastSend = 0;
    }
}

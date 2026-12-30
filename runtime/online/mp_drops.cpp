#include "mp_drops.h"
#include "mp.h"
#include "../diagnostics.h"
#include "../kernel/memory.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>

// CSpawnerBehaviour's spawn loop: this = r3, r4 = the items still allowed this frame; returns 1 once nothing is left.
// Its three entries: template string at this+32+8i, count (s16) at this+38+8i; this+56 = who gets the items.
extern "C" PPC_FUNC(__imp__sub_82136848);
// CCollectableBehaviour's message handler: a touch is type 9 with +36 == 4, the contact at +40, who touched at
// contact+112. That actor then collects the item (kept at this+36).
extern "C" PPC_FUNC(__imp__sub_8210CB70);
// The launch message the loop sends each item: (msg, kind, vector, f1 = speed, r7).
extern "C" PPC_FUNC(__imp__sub_82095A10);
PPC_EXTERN_FUNC(sub_821363E8);  // makes a generated object: (template name, hash, spawner actor, matrix, name*, 8)
PPC_EXTERN_FUNC(sub_822846C0);  // the game's name hash (text, seed)
PPC_EXTERN_FUNC(sub_8224CC08);  // the stream manager
PPC_EXTERN_FUNC(sub_8224D058);  // a string handle's text
PPC_EXTERN_FUNC(sub_82095BB0);  // the launch message's destructor
PPC_EXTERN_FUNC(sub_82093BE0);  // an actor message (msg, kind, actor, param); kind 2 = "go to param"
PPC_EXTERN_FUNC(sub_82093C48);  // its destructor
PPC_EXTERN_FUNC(sub_82090268);  // CActor: sends a message to its behaviours (actor, message)

namespace
{
    constexpr uint32_t LAUNCH_R7 = 0x8200213C;  // what the spawn loop passes
    constexpr uint32_t LAUNCH_KIND = 4, GO_TO_KIND = 2;
    constexpr uint8_t NOBODY = 0xFF;
    constexpr size_t HEAD = 4 + 8 + 1 + 4 + 12 + 12, TEMPLATE_MAX = 63;
    constexpr uint32_t MADE_PER_TICK = 8;
    constexpr uint64_t CREATE_FOR_MS = 2000, KEEP_QUEUED_MS = 60000;
    constexpr uint32_t MISSING_DIGESTS = 3;

    struct Drop
    {
        uint32_t level = 0;
        uint64_t name = 0;
        uint8_t collector = NOBODY;  // the slot of the player it flies to
        float speed = 0, pos[3]{}, dir[3]{ 0, 1, 0 };
        std::string tmpl;
        bool launched = false;  // host, while spawning: the launch of this one was seen
    };

    struct Queued
    {
        Drop drop;
        uint64_t since = 0, tried = 0;  // queued at; first failed creation at
    };

    mp::drops::Link g_link;
    bool g_spawning = false;                      // host: inside the spawn loop
    uint32_t g_collectorActor = 0;                // host: that loop's collector
    std::vector<Drop> g_made;                     // host: what that loop made
    std::unordered_map<uint64_t, Drop> g_live;    // host: its drops; client: the host's
    std::deque<Queued> g_queue;                   // client: to create
    std::unordered_set<uint64_t> g_taken;         // client: its own player took them
    std::unordered_map<uint64_t, uint32_t> g_missing;
    uint32_t g_sentTo = 0;                        // host: slots that got what lies around in this level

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

    uint64_t RawName(uint32_t actor) { return (uint64_t(LoadBE32(actor + 8)) << 32) | LoadBE32(actor + 12); }

    std::string GuestString(uint8_t* base, uint32_t address)
    {
        std::string out;
        if (!address)
            return out;
        for (uint32_t i = 0; i < TEMPLATE_MAX && base[address + i]; ++i)
            out += char(base[address + i]);
        return out;
    }

    uint32_t LocalIndex(uint32_t mine, uint32_t slot) { return slot == mine ? 0 : slot < mine ? slot + 1 : slot; }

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

    // u32 level, u64 name, u8 collector, f32 speed, 3 f32 place, 3 f32 direction, then the template's name.
    std::vector<uint8_t> Encode(const Drop& d)
    {
        std::vector<uint8_t> out(HEAD + d.tmpl.size());
        uint8_t* p = out.data();
        Put32(p, d.level);
        Put32(p + 4, uint32_t(d.name >> 32));
        Put32(p + 8, uint32_t(d.name));
        p[12] = d.collector;
        PutF(p + 13, d.speed);
        for (int c = 0; c < 3; ++c)
        {
            PutF(p + 17 + c * 4, d.pos[c]);
            PutF(p + 29 + c * 4, d.dir[c]);
        }
        memcpy(p + HEAD, d.tmpl.data(), d.tmpl.size());
        return out;
    }

    void SendTo(uint32_t slot, const Drop& d)
    {
        std::vector<uint8_t> data = Encode(d);
        mp::net::SendEvent(slot, mp::drops::EVENT_DROP, data.data(), data.size());
    }

    uint32_t FindActor(uint64_t name)
    {
        for (uint32_t actor : g_link.actors())
            if (g_link.name(actor) == name || RawName(actor) == name)
                return actor;
        return 0;
    }

    // The template's name as a guest string, kept for the whole run (the game may keep the pointer).
    uint32_t GuestTemplate(const std::string& tmpl)
    {
        static std::unordered_map<std::string, uint32_t> kept;
        uint32_t& at = kept[tmpl];
        if (!at && (at = GuestAlloc(TEMPLATE_MAX + 1)))
        {
            memcpy(g_memory.Translate(at), tmpl.c_str(), tmpl.size() + 1);
        }
        return at;
    }

    // Client: the host's item here, with its name, launched as the host's was.
    bool Create(PPCContext& ctx, uint8_t* base, const Drop& d)
    {
        static uint32_t matrix = GuestAlloc(64), name = GuestAlloc(8), direction = GuestAlloc(16),
                        message = GuestAlloc(128);
        uint32_t text = GuestTemplate(d.tmpl);
        if (!matrix || !name || !direction || !message || !text)
            return false;
        for (int i = 0; i < 16; ++i)
            StoreF(matrix + i * 4, i % 5 == 0 ? 1.0f : 0.0f);
        for (int c = 0; c < 3; ++c)
        {
            StoreF(matrix + 48 + c * 4, d.pos[c]);
            StoreF(direction + c * 4, d.dir[c]);
        }
        StoreF(direction + 12, 0.0f);
        StoreBE32(name, uint32_t(d.name >> 32));
        StoreBE32(name + 4, uint32_t(d.name));

        PPCContext call = ctx;
        call.r3.u64 = text;
        call.r4.u64 = 0;
        sub_822846C0(call, base);
        uint32_t hash = call.r3.u32;
        call = ctx;
        call.r3.u64 = text;
        call.r4.u64 = hash;
        call.r5.u64 = 0;
        call.r6.u64 = matrix;
        call.r7.u64 = name;
        call.r8.u64 = 8;
        sub_821363E8(call, base);
        uint32_t actor = call.r3.u32;
        if (!GuestPointer(actor))
            return false;

        call = ctx;
        call.r3.u64 = message;
        call.r4.u64 = LAUNCH_KIND;
        call.r5.u64 = direction;
        call.r7.u64 = LAUNCH_R7;
        call.f1.f64 = d.speed;
        __imp__sub_82095A10(call, base);
        call = ctx;
        call.r3.u64 = actor;
        call.r4.u64 = message;
        sub_82090268(call, base);
        call = ctx;
        call.r3.u64 = message;
        sub_82095BB0(call, base);

        uint32_t collector =
            d.collector == NOBODY ? 0 : g_link.playerActor(LocalIndex(g_link.mySlot, d.collector));
        if (collector)
        {
            call = ctx;
            call.r3.u64 = message;
            call.r4.u64 = GO_TO_KIND;
            call.r5.u64 = actor;
            call.r6.u64 = collector;
            sub_82093BE0(call, base);
            call = ctx;
            call.r3.u64 = actor;
            call.r4.u64 = message;
            sub_82090268(call, base);
            call = ctx;
            call.r3.u64 = message;
            sub_82093C48(call, base);
        }
        if (mp::Trace())
            Log("[mp][drop] made %s %016llX at (%.1f, %.1f, %.1f)", d.tmpl.c_str(), (unsigned long long)d.name,
                d.pos[0], d.pos[1], d.pos[2]);
        return true;
    }
}

namespace mp::drops
{
    bool Enabled()
    {
        static const bool on = [] {
            const char* e = getenv("CRASH_MP_DROPS");
            return !e || strcmp(e, "0");
        }();
        return on;
    }

    void Tick(PPCContext& ctx, uint8_t* base, const Link& link)
    {
        g_link = link;
        if (!Enabled() || !link.actors)
            return;
        if (link.host)
        {
            // Who just came into this level gets what lies around (at rest, where it is now).
            uint32_t fresh = link.inPlay & ~g_sentTo;
            if (!fresh)
                return;
            std::vector<uint32_t> actors = link.actors();
            if (actors.empty())
                return;
            for (uint32_t slot = 1; slot < link.players && slot < MAX_PLAYERS; ++slot)
            {
                if (!(fresh & (1u << slot)))
                    continue;
                for (uint32_t actor : actors)
                {
                    auto it = g_live.find(link.name(actor));
                    uint32_t xf = LoadBE32(actor + 44);
                    if (it == g_live.end() || !GuestPointer(xf))
                        continue;
                    Drop d = it->second;
                    for (int c = 0; c < 3; ++c)
                        d.pos[c] = LoadF(xf + 48 + c * 4);
                    d.speed = 0;
                    SendTo(slot, d);
                }
            }
            g_sentTo |= fresh;
            return;
        }
        if (!link.client || g_queue.empty())
            return;
        uint64_t now = mp::NowMs();
        uint32_t made = 0;
        std::erase_if(g_queue, [&](Queued& q) {
            if (q.drop.level != link.level)
                return now - q.since > KEEP_QUEUED_MS;  // for a level this machine is about to load
            if (made >= MADE_PER_TICK || link.actors().empty())
                return false;
            if (FindActor(q.drop.name))
                return true;
            made++;
            if (Create(ctx, base, q.drop))
                return true;
            if (!q.tried)
                q.tried = now;
            if (now - q.tried < CREATE_FOR_MS)
                return false;
            Log("[mp][drop] could not make %s %016llX", q.drop.tmpl.c_str(), (unsigned long long)q.drop.name);
            return true;
        });
    }

    void Receive(const uint8_t* data, size_t size)
    {
        if (!Enabled() || size <= HEAD || size > HEAD + TEMPLATE_MAX)
            return;
        Drop d;
        d.level = Get32(data);
        d.name = uint64_t(Get32(data + 4)) << 32 | Get32(data + 8);
        d.collector = data[12];
        d.speed = GetF(data + 13);
        for (int c = 0; c < 3; ++c)
        {
            d.pos[c] = GetF(data + 17 + c * 4);
            d.dir[c] = GetF(data + 29 + c * 4);
        }
        d.tmpl.assign(reinterpret_cast<const char*>(data) + HEAD, size - HEAD);
        if (g_taken.count(d.name))
            return;
        g_live[d.name] = d;
        g_queue.push_back({ d, mp::NowMs(), 0 });
    }

    void Created(uint8_t* base, uint32_t templateName, uint32_t matrix, uint32_t actor)
    {
        if (!g_spawning || !GuestPointer(actor) || !matrix)  // the matrix and vector are on the game's stack
            return;
        Drop d;
        d.level = g_link.level;
        d.name = RawName(actor);
        d.tmpl = GuestString(base, templateName);
        for (int c = 0; c < 3; ++c)
            d.pos[c] = LoadF(matrix + 48 + c * 4);
        if (g_collectorActor && g_link.playerActor)
            for (uint32_t i = 0; i < g_link.players && i < MAX_PLAYERS; ++i)
                if (g_link.playerActor(i) == g_collectorActor)
                    d.collector = uint8_t(i);  // on the host the index is the slot
        g_made.push_back(std::move(d));
    }

    void Gone(uint64_t name)
    {
        g_live.erase(name);
        g_missing.erase(name);
        std::erase_if(g_queue, [&](const Queued& q) { return q.drop.name == name; });
    }

    void PickedUp(uint64_t name)
    {
        if (!g_live.count(name))
            return;
        g_taken.insert(name);
        Gone(name);
    }

    bool Knows(uint64_t name) { return g_live.count(name) != 0; }

    void Missing(const std::vector<uint64_t>& names)
    {
        std::unordered_map<uint64_t, uint32_t> still;
        for (uint64_t name : names)
        {
            auto it = g_live.find(name);
            if (it == g_live.end())
                continue;
            auto before = g_missing.find(name);
            uint32_t count = 1 + (before == g_missing.end() ? 0 : before->second);
            if (count >= MISSING_DIGESTS)
            {
                Drop d = it->second;
                d.speed = 0;
                g_queue.push_back({ d, mp::NowMs(), 0 });
                if (mp::Trace())
                    Log("[mp][drop] %016llX is missing here: made again", (unsigned long long)name);
                count = 0;
            }
            still[name] = count;
        }
        g_missing.swap(still);
    }

    void NewLevel(uint32_t level)
    {
        g_link.level = level;
        std::erase_if(g_live, [&](const auto& e) { return e.second.level != level; });
        g_taken.clear();
        g_missing.clear();
        g_sentTo = 0;
    }

    void PlayerLeft(uint32_t slot)
    {
        if (slot < 32)
            g_sentTo &= ~(1u << slot);
    }

    void SessionReset()
    {
        g_live.clear();
        g_queue.clear();
        g_taken.clear();
        g_missing.clear();
        g_sentTo = 0;
        g_link = {};
    }
}

PPC_FUNC(sub_82095A10)
{
    if (g_spawning && !g_made.empty() && !g_made.back().launched && ctx.r5.u32)
    {
        Drop& d = g_made.back();
        for (int c = 0; c < 3; ++c)
            d.dir[c] = LoadF(ctx.r5.u32 + c * 4);
        d.speed = float(ctx.f1.f64);
        d.launched = true;
    }
    __imp__sub_82095A10(ctx, base);
}

PPC_FUNC(sub_82136848)
{
    mp::net::Role role = mp::drops::Enabled() ? mp::net::GameRole() : mp::net::Role::None;
    uint32_t spawner = ctx.r3.u32;
    if (role == mp::net::Role::Client && g_link.client && !g_link.elsewhere && GuestPointer(spawner))
    {
        // The host's drops come by EVENT_DROP: this spawner's collectables are not rolled here.
        for (uint32_t i = 0; i < 3; ++i)
        {
            if (!PPC_LOAD_U32(spawner + 32 + i * 8) || int16_t(PPC_LOAD_U16(spawner + 38 + i * 8)) <= 0)
                continue;
            PPCContext call = ctx;
            sub_8224CC08(call, base);
            call.r4.u64 = spawner + 32 + i * 8;
            sub_8224D058(call, base);
            if (GuestString(base, call.r3.u32).rfind("Collectables:", 0) == 0)
                PPC_STORE_U16(spawner + 38 + i * 8, 0);
        }
        __imp__sub_82136848(ctx, base);
        return;
    }
    if (role != mp::net::Role::Host || !g_link.host || !GuestPointer(spawner))
    {
        __imp__sub_82136848(ctx, base);
        return;
    }
    g_collectorActor = LoadBE32(spawner + 56);
    g_made.clear();
    g_spawning = true;
    __imp__sub_82136848(ctx, base);
    g_spawning = false;
    for (const Drop& d : g_made)
    {
        if (d.tmpl.rfind("Collectables:", 0) != 0)
            continue;
        g_live[d.name] = d;
        for (uint32_t slot = 1; slot < g_link.players && slot < mp::MAX_PLAYERS; ++slot)
            SendTo(slot, d);
        if (mp::Trace())
            Log("[mp][drop] %s %016llX at (%.1f, %.1f, %.1f) speed %.1f collector %08X", d.tmpl.c_str(),
                (unsigned long long)d.name, d.pos[0], d.pos[1], d.pos[2], d.speed, g_collectorActor);
    }
    g_made.clear();
}

PPC_FUNC(sub_8210CB70)
{
    // Client: only this machine's player collects. A remote player's copy here stands a little off the host's and
    // took items the host still had; what that player really takes goes away when the host says so.
    uint32_t msg = ctx.r5.u32;
    if (g_link.client && g_link.playerActor && msg && mp::drops::Enabled() &&
        mp::net::GameRole() == mp::net::Role::Client && PPC_LOAD_U32(msg + 4) == 9 && PPC_LOAD_U32(msg + 36) == 4)
    {
        uint32_t contact = PPC_LOAD_U32(msg + 40);  // on the game's stack
        uint32_t toucher = contact ? PPC_LOAD_U32(contact + 112) : 0;
        for (uint32_t i = 1; toucher && i < g_link.players && i < mp::MAX_PLAYERS; ++i)
            if (toucher == g_link.playerActor(i))
                return;
    }
    __imp__sub_8210CB70(ctx, base);
}

#include "mp_drops.h"
#include "mp.h"
#include "mp_actions.h"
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
PPC_EXTERN_FUNC(sub_821514E0);  // a collectable's state change: (controller, actor, state); the clock is controller+192

namespace
{
    constexpr uint32_t LAUNCH_R7 = 0x8200213C;  // what the spawn loop passes
    constexpr uint32_t LAUNCH_KIND = 5, GO_TO_KIND = 2;
    constexpr uint8_t NOBODY = 0xFF;
    constexpr size_t HEAD = 4 + 8 + 1 + 4 + 12 + 12, TEMPLATE_MAX = 63;
    constexpr uint32_t MADE_PER_TICK = 8;
    constexpr uint64_t CREATE_FOR_MS = 2000, KEEP_QUEUED_MS = 60000;
    constexpr uint32_t MISSING_DIGESTS = 3;
    constexpr size_t STATE_SIZE = 4 + 8 + 1 + 4 + 12;
    constexpr uint64_t REST_WAIT_MS = 400;  // client: a word "at rest" waits this long for its own copy to come to rest
    constexpr uint32_t CONTROLLER = 0x1C, C_TIME = 192, C_STATE = 196, C_LIFE = 216;  // actor and controller offsets
    constexpr uint32_t STATE_REST = 3, STATE_BLINK = 6;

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
    bool g_hostCreates = false;                   // client: the host said it makes the drops (EVENT_DROP of 1 byte)
    // The touch that counts for a drop: its winner's slot, kept after the drop is gone (a late claim is still answered).
    std::unordered_map<uint64_t, uint32_t> g_winner;
    std::unordered_set<uint64_t> g_claimed;       // client: drops this machine's player touched first (EVENT_CLAIM sent)
    std::unordered_set<uint64_t> g_dropNames;     // client: every drop of this level, also once it is gone
    std::unordered_set<uint64_t> g_pendingTaken;  // client: drops with a word from the host still to act on
    std::unordered_map<uint64_t, uint64_t> g_wonAt;  // host: when, so a pickup that never completes frees the item
    constexpr uint64_t WIN_HOLDS_MS = 6000;          // longer than the host takes to give a claimed item (mp_net.cpp)
    // Claims and takes as they arrive (name, slot or winner), taken by Tick.
    std::vector<std::pair<uint64_t, uint32_t>> g_claimsIn, g_takenIn;

    // The state words of the drops (EVENT_DROP_STATE). Host: the last state seen per drop, and the last word told.
    struct Word
    {
        uint32_t level = 0;
        uint8_t state = 0;
        float time = 0, pos[3]{};
        uint64_t since = 0;    // client: when it came
        bool applied = false;  // client: done (again once Missing made the drop again)
    };
    std::unordered_map<uint64_t, uint8_t> g_hostState;
    std::unordered_map<uint64_t, Word> g_hostWords;
    std::unordered_map<uint64_t, Word> g_words;  // client: the host's last word per drop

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
        if (collector && d.collector == g_link.mySlot)
            g_claimed.insert(d.name);  // it flies to this machine's player by itself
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
        // Its life runs out on the host only: the host's removal comes as EVENT_GONE (its blinking is the host's word).
        if (uint32_t controller = LoadBE32(actor + CONTROLLER); GuestPointer(controller))
            StoreF(controller + C_LIFE, -1.0f);
        if (mp::Trace())
            Log("[mp][drop] made %s %016llX at (%.1f, %.1f, %.1f)", d.tmpl.c_str(), (unsigned long long)d.name,
                d.pos[0], d.pos[1], d.pos[2]);
        return true;
    }

    void PutName(uint8_t* p, uint64_t name)
    {
        Put32(p, uint32_t(name >> 32));
        Put32(p + 4, uint32_t(name));
    }

    uint64_t GetName(const uint8_t* p) { return uint64_t(Get32(p)) << 32 | Get32(p + 4); }

    // The slot of a game player index (LocalIndex's inverse).
    uint32_t SlotOf(uint32_t mine, uint32_t index) { return index == 0 ? mine : index - 1 < mine ? index - 1 : index; }

    // The game player index of a toucher (this machine's player is 0), -1 if it is none of the players.
    int PlayerIndex(uint32_t toucher)
    {
        for (uint32_t i = 0; i < g_link.players && i < mp::MAX_PLAYERS; ++i)
            if (g_link.playerActor(i) == toucher)
                return int(i);
        return mp::actions::RiderOf(toucher);
    }

    // Host: its word on a drop, to every client (a claimant that lost is told by ApplyClaims).
    void SendTaken(uint32_t slot, uint64_t name, uint32_t winner)
    {
        uint8_t data[9];
        PutName(data, name);
        data[8] = uint8_t(winner);
        mp::net::SendEvent(slot, mp::drops::EVENT_TAKEN, data, sizeof(data));
    }

    // Host, client: a drop's state word (u32 level, u64 name, u8 state, f32 time, 3 f32 place).
    void SendState(uint32_t slot, uint64_t name, const Word& w)
    {
        uint8_t data[STATE_SIZE];
        Put32(data, w.level);
        PutName(data + 4, name);
        data[12] = w.state;
        PutF(data + 13, w.time);
        for (int c = 0; c < 3; ++c)
            PutF(data + 17 + c * 4, w.pos[c]);
        mp::net::SendEvent(slot, mp::drops::EVENT_DROP_STATE, data, sizeof(data));
    }

    void SetWinner(uint64_t name, uint32_t slot)
    {
        g_winner[name] = slot;
        g_wonAt[name] = mp::NowMs();
        for (uint32_t k = 1; k < g_link.players && k < mp::MAX_PLAYERS; ++k)
            SendTaken(k, name, slot);
        if (mp::Trace())
            Log("[mp][drop] %016llX won by player %u", (unsigned long long)name, slot + 1);
    }

    // Host: the winner of a drop, dropped once its time is over (the item is still here: nobody got it).
    void Expire(uint64_t name, uint32_t asker)
    {
        auto won = g_winner.find(name);
        if (won != g_winner.end() && won->second != asker && mp::NowMs() - g_wonAt[name] > WIN_HOLDS_MS)
            g_winner.erase(won);
    }

    // Host: the first claim wins; a later claim from another player is answered with the winner.
    void ApplyClaims(const std::vector<std::pair<uint64_t, uint32_t>>& claims)
    {
        for (const auto& [name, slot] : claims)
        {
            Expire(name, slot);
            auto won = g_winner.find(name);
            if (won == g_winner.end())
                SetWinner(name, slot);
            else if (won->second != slot)
                SendTaken(slot, name, won->second);
        }
    }

    // Client: the host's word on a drop this machine may have touched. The winner's copy gets the item (its touch
    // counts there); a claimant that lost cuts its flight at once. A drop not made here yet waits for it.
    void ApplyTakes(PPCContext& ctx, uint8_t* base)
    {
        std::vector<uint64_t> names(g_pendingTaken.begin(), g_pendingTaken.end());
        for (uint64_t name : names)
        {
            auto won = g_winner.find(name);
            if (won == g_winner.end())
            {
                g_pendingTaken.erase(name);
                continue;
            }
            uint32_t winner = won->second;
            bool claimed = g_claimed.count(name) != 0;
            if (!FindActor(name))
            {
                auto queued = std::find_if(g_queue.begin(), g_queue.end(),
                                           [&](const Queued& q) { return q.drop.name == name; });
                if (queued == g_queue.end())
                {
                    g_pendingTaken.erase(name);  // gone already
                    continue;
                }
                if (winner != g_link.mySlot)
                {
                    std::erase_if(g_queue, [&](const Queued& q) { return q.drop.name == name; });
                    g_pendingTaken.erase(name);  // another player won it before it was made here
                }
                continue;
            }
            bool done;
            if (winner == g_link.mySlot)
                done = claimed || g_link.bring(ctx, base, name, 0);
            else if (claimed)
            {
                mp::drops::Gone(name);
                g_claimed.erase(name);  // NotMine: its removal is not a pickup
                g_link.remove(name);
                if (mp::Trace())
                    Log("[mp][drop] %016llX cancelled: player %u was first", (unsigned long long)name, winner + 1);
                done = true;
            }
            else
                done = g_link.bring(ctx, base, name, LocalIndex(g_link.mySlot, winner));
            if (done)
                g_pendingTaken.erase(name);
        }
    }

    // Host: a drop that came to rest or started blinking is told to the served clients, once per change of state.
    void HostStates(const mp::drops::Link& link)
    {
        for (uint32_t actor : link.actors())
        {
            uint64_t name = link.name(actor);
            auto it = g_live.find(name);
            uint32_t controller = LoadBE32(actor + CONTROLLER), xf = LoadBE32(actor + 44);
            if (it == g_live.end() || !GuestPointer(controller) || !GuestPointer(xf))
                continue;
            uint8_t state = uint8_t(LoadBE32(controller + C_STATE));
            auto prev = g_hostState.find(name);
            if (prev != g_hostState.end() && prev->second == state)
                continue;
            g_hostState[name] = state;
            if (state != STATE_REST && state != STATE_BLINK)
                continue;
            Word w;
            w.level = it->second.level;
            w.state = state;
            w.time = LoadF(controller + C_TIME);
            for (int c = 0; c < 3; ++c)
                w.pos[c] = LoadF(xf + 48 + c * 4);
            g_hostWords[name] = w;
            for (uint32_t slot = 1; slot < link.players && slot < mp::MAX_PLAYERS; ++slot)
                if (g_sentTo & (1u << slot))
                    SendState(slot, name, w);
            if (mp::Trace())
                Log("[mp][drop] %016llX state %u at %.1f s (%.1f, %.1f, %.1f)", (unsigned long long)name, unsigned(state),
                    w.time, w.pos[0], w.pos[1], w.pos[2]);
        }
    }

    // Client: the host's last word on each drop, put in place and set the way the host set it. A rest word waits for
    // this machine's own copy to come to rest, REST_WAIT_MS at most. Not on a drop this machine's player touched or
    // that the host gave to someone (their copy is taken anyway), nor while this copy is not in play (0, 4, 5).
    void ApplyWords(PPCContext& ctx, uint8_t* base, const mp::drops::Link& link)
    {
        if (!link.place)
            return;
        uint64_t now = mp::NowMs();
        for (auto& [name, w] : g_words)
        {
            if (w.applied || w.level != link.level || g_claimed.count(name) || g_winner.count(name))
                continue;
            uint32_t actor = FindActor(name);
            uint32_t controller = actor ? LoadBE32(actor + CONTROLLER) : 0;
            if (!GuestPointer(controller))
                continue;
            uint32_t local = LoadBE32(controller + C_STATE);
            if (local == 0 || local == 4 || local == 5)
                continue;
            if (w.state == STATE_REST && local != STATE_REST && now - w.since < REST_WAIT_MS)
                continue;
            link.place(ctx, base, name, w.pos[0], w.pos[1], w.pos[2]);
            PPCContext call = ctx;
            call.r3.u64 = controller;
            call.r4.u64 = actor;
            call.r5.u64 = w.state;
            sub_821514E0(call, base);
            if (w.state == STATE_BLINK)
                StoreF(controller + C_TIME, w.time);
            w.applied = true;
            if (mp::Trace())
                Log("[mp][drop] %016llX set to state %u (was %u)", (unsigned long long)name, unsigned(w.state),
                    unsigned(local));
        }
    }

    void ForgetStates()
    {
        g_hostState.clear();
        g_hostWords.clear();
        g_words.clear();
    }

    void ForgetWinners()
    {
        g_winner.clear();
        g_claimed.clear();
        g_pendingTaken.clear();
        g_dropNames.clear();
        g_wonAt.clear();
        g_claimsIn.clear();
        g_takenIn.clear();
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
        std::vector<std::pair<uint64_t, uint32_t>> claims, taken;
        claims.swap(g_claimsIn);
        taken.swap(g_takenIn);
        for (const auto& [name, winner] : taken)
        {
            g_winner[name] = winner;
            g_pendingTaken.insert(name);
        }
        if (link.host)
        {
            ApplyClaims(claims);
            // Who just came into this level is told that the host makes the drops (1 byte: the client stops making
            // its own), then gets what lies around (at rest, where it is now). A slot is served only once it could be.
            g_sentTo &= link.here;  // who left the level is served again when it comes back; a knock-out is not leaving
            HostStates(link);         // the served clients: a drop at rest or blinking, the word once
            uint32_t fresh = link.inPlay & ~g_sentTo;
            if (!fresh)
                return;
            std::vector<uint32_t> actors = link.actors();
            if (actors.empty())
                return;  // not ready: next frame (a player in the level is an actor)
            for (uint32_t slot = 1; slot < link.players && slot < MAX_PLAYERS; ++slot)
            {
                if (!(fresh & (1u << slot)))
                    continue;
                uint8_t announce = 1;
                mp::net::SendEvent(slot, EVENT_DROP, &announce, 1);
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
                    if (auto word = g_hostWords.find(d.name); word != g_hostWords.end())
                        SendState(slot, d.name, word->second);  // after its drop: the last word it has
                }
                g_sentTo |= 1u << slot;
            }
            return;
        }
        if (!link.client)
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
        ApplyWords(ctx, base, link);
        if (!g_pendingTaken.empty() && !link.actors().empty())
            ApplyTakes(ctx, base);
    }

    void Receive(const uint8_t* data, size_t size)
    {
        if (!Enabled())
            return;
        if (size == 1)  // the host makes the drops from now on
        {
            g_hostCreates = true;
            return;
        }
        if (size <= HEAD || size > HEAD + TEMPLATE_MAX)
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
        g_dropNames.insert(d.name);
        g_queue.push_back({ d, mp::NowMs(), 0 });
    }

    void ReceiveClaim(uint32_t slot, const uint8_t* data, size_t size)
    {
        if (!Enabled() || size < 8)
            return;
        g_claimsIn.push_back({ GetName(data), slot });
    }

    void ReceiveTaken(const uint8_t* data, size_t size)
    {
        if (!Enabled() || size < 9)
            return;
        g_takenIn.push_back({ GetName(data), data[8] });
    }

    void ReceiveState(const uint8_t* data, size_t size)
    {
        if (!Enabled() || size < STATE_SIZE)
            return;
        Word w;
        w.level = Get32(data);
        uint64_t name = GetName(data + 4);
        w.state = data[12];
        w.time = GetF(data + 13);
        for (int c = 0; c < 3; ++c)
            w.pos[c] = GetF(data + 17 + c * 4);
        w.since = mp::NowMs();
        g_words[name] = w;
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
        g_hostState.erase(name);
        g_hostWords.erase(name);
        g_words.erase(name);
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

    // Not by g_live: the game deletes a removed item later, when the host's word has already taken it off.
    bool NotMine(uint64_t name) { return g_dropNames.count(name) != 0 && !g_claimed.count(name); }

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
                g_winner.erase(name);  // still on the host: whoever was said to have it did not get it
                g_claimed.erase(name);
                if (auto word = g_words.find(name); word != g_words.end())
                    word->second.applied = false;  // made again: the last word goes on it again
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
        // Words of this level may come before the level is loaded here (as the drops do): only the others go.
        std::erase_if(g_words, [&](const auto& e) { return e.second.level != level; });
        std::erase_if(g_hostWords, [&](const auto& e) { return e.second.level != level; });
        std::erase_if(g_hostState, [&](const auto& e) { return !g_live.count(e.first); });
        g_taken.clear();
        g_missing.clear();
        g_sentTo = 0;
        ForgetWinners();
    }

    void Reloaded()
    {
        g_live.clear();
        g_missing.clear();
        g_taken.clear();
        g_sentTo = 0;  // g_queue stays: its entries are for the level being loaded
        ForgetStates();
        ForgetWinners();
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
        g_hostCreates = false;
        ForgetStates();
        ForgetWinners();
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
    if (role == mp::net::Role::Client && g_link.client && !g_link.elsewhere && g_hostCreates && GuestPointer(spawner))
    {
        // The host makes the drops and sends them by EVENT_DROP: this spawner's collectables are not rolled here.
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
    // A drop's touch counts for one player: the host says who (EVENT_TAKEN), and a client's own touch is claimed
    // (EVENT_CLAIM). Level items count wherever they are touched.
    uint32_t msg = ctx.r5.u32, item = ctx.r4.u32, behaviour = ctx.r3.u32;
    bool touch = mp::drops::Enabled() && msg && PPC_LOAD_U32(msg + 4) == 9 && PPC_LOAD_U32(msg + 36) == 4;
    uint32_t contact = touch ? PPC_LOAD_U32(msg + 40) : 0;  // on the game's stack
    uint32_t toucher = contact ? PPC_LOAD_U32(contact + 112) : 0;
    uint64_t name = GuestPointer(item) ? RawName(item) : 0;
    int index = toucher && g_link.playerActor ? PlayerIndex(toucher) : -1;
    bool drop = index >= 0 && name && mp::drops::Knows(name);
    if (drop)
    {
        uint32_t slot = SlotOf(g_link.mySlot, uint32_t(index));
        if (g_link.host)
            Expire(name, slot);
        auto won = g_winner.find(name);
        bool has = won != g_winner.end();
        // The host: a player other than the winner is ignored. A client: its own player only while it is the winner
        // (or there is none), a remote one only when it is the winner.
        bool allowed = g_link.host ? !has || won->second == slot : has ? won->second == slot : slot == g_link.mySlot;
        if (!allowed)
            return;
    }
    else if (touch && index > 0 && g_link.client && mp::Trace())
        Log("[mp][pickup] player %u takes a level item here", unsigned(index));

    bool watch = drop && GuestPointer(behaviour);
    uint32_t before = watch ? PPC_LOAD_U32(behaviour + 36) : 0;
    __imp__sub_8210CB70(ctx, base);
    if (!watch || before || !PPC_LOAD_U32(behaviour + 36))
        return;  // not a touch that was accepted
    uint32_t slot = SlotOf(g_link.mySlot, uint32_t(index));
    if (g_link.host)
    {
        if (!g_winner.count(name))
            SetWinner(name, slot);
    }
    else if (slot == g_link.mySlot && g_claimed.insert(name).second)
    {
        uint8_t data[8];
        PutName(data, name);
        mp::net::SendEvent(0, mp::drops::EVENT_CLAIM, data, sizeof(data));
        if (mp::Trace())
            Log("[mp][drop] %016llX claimed", (unsigned long long)name);
    }
}

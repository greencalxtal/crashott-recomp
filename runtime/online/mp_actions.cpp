// A character's action is a node of its fight tree, and every change of node goes through
// sub_820A0FA0(context, node, exit): context +16 the actor (a player's Crash has one), +72 the current node;
// the exit runs the script of the move. Where the nodes are in memory differs from machine to machine (and
// run to run), so they are sent as their tree and their number in it. A node: +8 / +12 name hashes, +16 its
// parent, +20 the children's count, +28 their array, +32 low half the number (file order). The trees hang
// from one root. Changes without an exit are made by the game's code, with state of its own, so
// each machine makes those itself, except the move with which a titan's rider gets on: that one is a move of two,
// sent with the pair (MountSync). Getting on a titan is sent apart: the titan's name, for
// CJackingBehaviour::StartJacking (sub_82120C08) on the copy. The titan a player rides has a tree of its
// own, which follows that player's machine the same way (left to decide by itself, a copy of it can throw
// its rider off and die).

#include "mp_actions.h"

#include "mp.h"
#include "mp_sim.h"
#include "../diagnostics.h"
#include "../kernel/kernel.h"
#include "../kernel/memory.h"

#include <ppc_config.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>

extern "C" PPC_FUNC(__imp__sub_820A0FA0);
extern "C" PPC_FUNC(__imp__sub_820A0BE0);  // the same change for a character leading a move with a partner
extern "C" PPC_FUNC(__imp__sub_820A0888);  // (context, partner's, exit): waits for the partner to lead
PPC_EXTERN_FUNC(sub_820A0460);              // (context, state, partner's context): links or frees it
PPC_EXTERN_FUNC(sub_820A0838);              // (context, partner's): it will lead, and the partner updates after it
extern "C" PPC_FUNC(__imp__sub_820A0580);  // starts the clip (+84) of a context's new node
extern "C" PPC_FUNC(__imp__sub_82120C08);
extern "C" PPC_FUNC(__imp__sub_82128A30);
extern "C" PPC_FUNC(__imp__sub_8238A588);  // normalises a locomotion action's movement vector (r4)
extern "C" PPC_FUNC(__imp__sub_8238A278);  // picks a locomotion node's clip (r3) for its speed
PPC_EXTERN_FUNC(sub_82380760);  // finds an entry of a game map (r3 map, r4 hash function, r5 key)
PPC_EXTERN_FUNC(sub_821212C8);  // (jacking behaviour): ends the jack it is in (EndJacking with its own two)
extern "C" PPC_FUNC(__imp__sub_820B84F8);  // sets up a move's leap towards what it aims at

namespace
{
    constexpr uint32_t CONTEXT_ACTOR = 16, CONTEXT_NODE = 72, JACKING_ACTOR = 28;
    constexpr uint32_t NODE_PARENT = 16, NODE_COUNT = 20, NODE_CHILDREN = 28, NODE_NUMBER = 32;
    // A move of two: one leads (its nodes carry the partner's too), the other waits. A titan leads its rider's.
    constexpr uint32_t CONTEXT_SYNC = 148, SYNC_LEADS = 1, SYNC_WAITING = 2, CONTEXT_PARTNER = 152;
    constexpr uint32_t KIND_PAIR = 6;  // high half of a node's +32: a move of two
    constexpr size_t KEPT = 32, EVENT = 24, HEADER = 12;  // the last KEPT go in every packet (lost ones)
    constexpr uint64_t RESEND_MS = 50, RESEND_FOR_MS = 1000;

    enum : uint32_t { NODE = 1, JACK = 2, TITAN_NODE = 3, RIDE_NODE = 4, WAIT = 5 };

    struct Event
    {
        // NODE / TITAN_NODE: the node's number, the exit's, the tree's name (two words). JACK: the titan's name
        // (high, low), 0, 0. RIDE_NODE: as TITAN_NODE, changed while leading its rider (sub_820A0BE0).
        // WAIT: the exit the player's Crash waits for its titan with, 0, the tree's name.
        uint32_t sequence, kind, a, b, check1, check2;
    };

    bool Pointer(uint32_t p) { return (p >= 0x40000000 && p < 0x7F000000) || (p >= 0xA0000000 && p < 0xC0000000); }

    std::deque<Event> g_sent;  // this player's last actions
    uint32_t g_sequence = 0;
    uint64_t g_lastSend = 0, g_lastEvent = 0;
    bool g_fresh = false;

    std::deque<Event> g_queue[mp::MAX_PLAYERS];             // by slot, still to apply
    uint32_t g_received[mp::MAX_PLAYERS]{};                 // the newest sequence taken
    bool g_following[mp::MAX_PLAYERS]{};                    // that slot's machine has spoken in this level
    std::map<uint32_t, uint32_t> g_contexts;                        // an actor -> this machine's context
    Event g_wait[mp::MAX_PLAYERS]{};                        // by slot: its last WAIT (kind 0 = none)
    // By slot: the titan it gets on in the move being replayed (0 = none). The move's script starts the jack, after the
    // rider left its own move: started before, leaving that move gave the rider its gravity back and it fell for as
    // long as it rode.
    uint32_t g_gettingOn[mp::MAX_PLAYERS]{};
    uint32_t g_titan[mp::MAX_PLAYERS]{};                    // by player index here: the titan it got on last

    // CRASH_MP_MOUNT=0: only the jack is sent, not the moves of a titan and its rider (the rider stuck behind it).
    bool MountSync()
    {
        static const bool off = [] {
            const char* e = getenv("CRASH_MP_MOUNT");
            return e && !strcmp(e, "0");
        }();
        return !off;
    }

    uint32_t Actor(uint32_t index)
    {
        uint32_t crash = mp::PlayerCrash(index);
        uint32_t physics = crash ? LoadBE32(crash + 0xDC) : 0;
        uint32_t actor = Pointer(physics) ? LoadBE32(physics + 96) : 0;
        return Pointer(actor) ? actor : 0;
    }

    void Put(std::vector<uint8_t>& out, uint32_t v)
    {
        for (int i = 3; i >= 0; --i)
            out.push_back(uint8_t(v >> (i * 8)));
    }
    uint32_t Get(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }

    thread_local int t_depth = 0;  // transitions the game makes inside another one are not events of their own
    thread_local bool t_replaying = false;  // in Apply, making another machine's move

    // Which player of this machine an actor is (-1 = none).
    int PlayerOf(uint32_t actor)
    {
        for (uint32_t i = 0; i < mp::MAX_PLAYERS; ++i)
            if (mp::PlayerCrash(i) && actor == Actor(i))
                return int(i);
        return -1;
    }

    uint32_t Number(uint32_t node) { return LoadBE32(node + NODE_NUMBER) & 0xFFFF; }

    bool IsPair(uint32_t node) { return LoadBE32(node + NODE_NUMBER) >> 16 == KIND_PAIR; }

    // The tree a node is in: its ancestor right under the trees' root (0 = none).
    uint32_t TreeOf(uint32_t node)
    {
        for (int depth = 0; Pointer(node) && depth < 64; ++depth)
        {
            uint32_t parent = LoadBE32(node + NODE_PARENT);
            if (!Pointer(parent))
                return 0;
            if (!Pointer(LoadBE32(parent + NODE_PARENT)))
                return node;
            node = parent;
        }
        return 0;
    }

    struct Tree
    {
        uint32_t top = 0;
        std::map<uint32_t, uint32_t> nodes;  // number -> node, read on first use
    };
    std::map<std::pair<uint32_t, uint32_t>, Tree> g_trees;  // by name, as this machine meets them

    void Meet(uint32_t node)
    {
        if (uint32_t top = TreeOf(node))
        {
            Tree& tree = g_trees[{ LoadBE32(top + 8), LoadBE32(top + 12) }];
            if (tree.top != top)
                tree = { top, {} };
        }
    }

    void Read(Tree& tree, uint32_t node, int depth)
    {
        tree.nodes.emplace(Number(node), node);
        uint32_t count = LoadBE32(node + NODE_COUNT), children = LoadBE32(node + NODE_CHILDREN);
        if (depth > 64 || count > 4096 || !Pointer(children))
            return;
        for (uint32_t i = 0; i < count; ++i)
            if (uint32_t child = LoadBE32(children + i * 4); Pointer(child) && LoadBE32(child + NODE_PARENT) == node)
                Read(tree, child, depth + 1);
    }

    // The node of that number in the tree of that name (0 = not here).
    uint32_t Find(uint32_t name1, uint32_t name2, uint32_t number)
    {
        auto it = g_trees.find({ name1, name2 });
        if (it == g_trees.end())
            return 0;
        if (it->second.nodes.empty())
            Read(it->second, it->second.top, 0);
        auto node = it->second.nodes.find(number);
        return node == it->second.nodes.end() ? 0 : node->second;
    }

    constexpr uint32_t TITANS = 0x824A76A4 + 24;  // CGameDatabase: what players 1 / 2 ride
    constexpr uint64_t MOUNT_MS = 6000;
    bool g_mounted[mp::MAX_PLAYERS]{};     // it was seen on that titan
    uint64_t g_titanAt[mp::MAX_PLAYERS]{};  // when it got on
    constexpr uint64_t EJECT_MS = 300;
    uint32_t g_ejecting = 0;  // the titan this machine's player is being thrown off (the host's got it first)
    uint64_t g_ejectedAt = 0;
    uint32_t g_standing = 0, g_lastNode = 0;  // the move this machine's player stands in: the last one it held on foot
    uint64_t g_lastNodeAt = 0;

    // A titan its rider got off is the host's again.
    void Dismounted()
    {
        for (uint32_t i = 0; i < mp::MAX_PLAYERS; ++i)
        {
            if (!g_titan[i] || (i == 0 && g_ejecting))
                continue;
            bool on = i < 2 ? LoadBE32(TITANS + i * 4) == g_titan[i] : !mp::PlayerOnFoot(i);
            g_mounted[i] |= on;
            if (!on && (g_mounted[i] || mp::NowMs() - g_titanAt[i] > MOUNT_MS))
            {
                if (mp::Trace())
                    Log("[act] slot %u is off its titan @%08X (seen on it %d, game says %08X)", mp::PlayerSlot(i) + 1, g_titan[i],
                        int(g_mounted[i]), i < 2 ? LoadBE32(TITANS + i * 4) : 0);
                g_titan[i] = 0;
            }
        }
    }

    // CRASH_MP_NPC_TRACE: every 50 ms where a rider is on its titan, and the move of both.
    void TraceRiders()
    {
        static const bool on = getenv("CRASH_MP_NPC_TRACE") != nullptr;
        static uint64_t last = 0;
        uint64_t now = mp::NowMs();
        if (!on || now - last < 50)
            return;
        last = now;
        for (uint32_t i = 0; i < mp::MAX_PLAYERS; ++i)
        {
            uint32_t actor = g_titan[i] ? Actor(i) : 0;
            if (!actor || !Pointer(LoadBE32(actor + 44)) || !Pointer(LoadBE32(g_titan[i] + 44)))
                continue;
            float d[3], at[3];
            for (int k = 0; k < 3; ++k)
            {
                uint32_t a = LoadBE32(LoadBE32(actor + 44) + 48 + k * 4), b = LoadBE32(LoadBE32(g_titan[i] + 44) + 48 + k * 4);
                float fa;
                memcpy(&fa, &a, 4), memcpy(&at[k], &b, 4);
                d[k] = fa - at[k];
            }
            char moves[2][96];
            uint32_t who[2] = { g_titan[i], actor };
            for (int k = 0; k < 2; ++k)
            {
                auto it = g_contexts.find(who[k]);
                uint32_t c = it == g_contexts.end() ? 0 : it->second, node = c ? LoadBE32(c + CONTEXT_NODE) : 0, sub = c ? LoadBE32(c + 76) : 0,
                         t = c ? LoadBE32(c + 124) : 0;
                float time;
                memcpy(&time, &t, 4);
                snprintf(moves[k], sizeof(moves[k]), "%u/%u state %u time %.2f clip %08X", Pointer(node) ? Number(node) : 0,
                         Pointer(sub) ? Number(sub) : 0, c ? LoadBE32(c + CONTEXT_SYNC) : 9, time, c ? LoadBE32(c + 84) : 0);
            }
            Log("[ride] t=%llu slot %u at (%.2f, %.2f, %.2f) from its titan (%.2f, %.2f, %.2f) | titan %s | rider %s",
                (unsigned long long)now, mp::PlayerSlot(i) + 1, d[0], d[1], d[2], at[0], at[1], at[2], moves[0], moves[1]);
        }
    }

    struct Npc
    {
        mp::follow::Node node;       // the last change (the host's: its own; a client's: applied)
        uint32_t reached = 0;        // the node it led to here
        uint64_t drivenAt = 0, wrongSince = 0;
        bool any = false;
    };
    std::map<uint32_t, Npc> g_npcs;  // by actor

    std::map<uint32_t, uint64_t> g_names;  // titans ridden once: their name before

    bool Driven(uint32_t actor)
    {
        auto it = g_npcs.find(actor);
        return it != g_npcs.end() && it->second.drivenAt && mp::NowMs() - it->second.drivenAt < 500;
    }

    // This machine's player has grabbed that character and waits for it to begin the move that puts it on: its own next
    // move is that answer. A client's titans take the host's moves only, so one that the client had not just hit never
    // answered, and its player hung there for good. CRASH_MP_GRAB=0 (tests): as it was.
    bool Grabbed(uint32_t context)
    {
        static const bool off = [] {
            const char* e = getenv("CRASH_MP_GRAB");
            return e && !strcmp(e, "0");
        }();
        uint32_t actor = Actor(0);
        auto own = g_contexts.find(actor);
        return !off && actor && own != g_contexts.end() && LoadBE32(own->second + CONTEXT_ACTOR) == actor &&
               LoadBE32(own->second + CONTEXT_SYNC) == SYNC_WAITING && LoadBE32(own->second + CONTEXT_PARTNER) == context;
    }

    // The player (index here) who is on that actor, -1 = none.
    int RiderOf(uint32_t actor)
    {
        for (uint32_t i = 0; i < mp::MAX_PLAYERS; ++i)
            if (g_titan[i] == actor && actor)
                return int(i);
        return -1;
    }

    void SetRidden(int player, uint32_t titan)
    {
        for (uint32_t& t : g_titan)
            if (t == titan)
                t = 0;
        g_titan[player] = titan;
        g_mounted[player] = false;
        g_titanAt[player] = mp::NowMs();
    }

    void Link(PPCContext& ctx, uint8_t* base, uint32_t context, uint32_t state, uint32_t partner)
    {
        PPCContext call = ctx;
        call.r3.u64 = context;
        call.r4.u64 = state;
        call.r5.u64 = partner;
        sub_820A0460(call, base);
    }

    // The rider's and its titan's contexts, as the rider's machine had them when it got on: the rider waits (its exit's
    // script, run when the titan starts, takes it off its own physics), the titan leads.
    bool Pair(PPCContext& ctx, uint8_t* base, uint32_t slot, uint32_t rider, uint32_t titan)
    {
        auto r = g_contexts.find(rider), t = g_contexts.find(titan);
        if (r == g_contexts.end() || t == g_contexts.end() || LoadBE32(r->second + CONTEXT_ACTOR) != rider ||
            LoadBE32(t->second + CONTEXT_ACTOR) != titan)
            return false;
        const Event wait = g_wait[slot];
        g_wait[slot].kind = 0;
        Meet(LoadBE32(r->second + CONTEXT_NODE));
        uint32_t exit = wait.kind ? Find(wait.check1, wait.check2, wait.a) : 0;
        if (exit)
        {
            PPCContext call = ctx;
            call.r3.u64 = r->second;
            call.r4.u64 = t->second;
            call.r5.u64 = exit;
            __imp__sub_820A0888(call, base);
        }
        else
            Link(ctx, base, r->second, SYNC_WAITING, t->second);
        if (mp::Trace())
            Log("[act] slot %u waits for its titan, exit %u", slot + 1, exit ? wait.a : 0);
        // As the game pairs them (sub_8210B488). Without the order the rider's pose was made before the titan's: with the
        // titan standing or walking its clip kept the way it moves the body, drawn that much above and behind its place.
        PPCContext call = ctx;
        call.r3.u64 = t->second;
        call.r4.u64 = r->second;
        static const bool order = [] {
            const char* e = getenv("CRASH_MP_RIDER_ORDER");
            return !e || strcmp(e, "0");
        }();
        if (order)
            sub_820A0838(call, base);
        Link(ctx, base, t->second, SYNC_LEADS, r->second);
        return true;
    }

    void Record(uint32_t kind, uint32_t a, uint32_t b, uint32_t check1, uint32_t check2)
    {
        g_sent.push_back({ ++g_sequence, kind, a, b, check1, check2 });
        if (g_sent.size() > KEPT)
            g_sent.pop_front();
        g_fresh = true;
        g_lastEvent = mp::NowMs();
    }
}

// A move that leaps at its target (the lunge at a stunned titan): (action, own position, the move's data). The target
// is the one this machine's targeting picked for that character (action +20, else +40), and the copy of another
// machine's player may have none: the game then read address 0. No leap there; its machine says where it goes.
// CRASH_MP_BLIND=1 (tests): a replayed move never has a target.
PPC_FUNC(sub_820B84F8)
{
    static const bool blind = getenv("CRASH_MP_BLIND") != nullptr;
    uint32_t action = ctx.r3.u32, data = ctx.r5.u32;
    if (mp::Online() && ((!LoadBE32(action + 20) && !LoadBE32(action + 40)) || (blind && t_replaying)) &&
        LoadBE32(data + 84) < 2)  // this kind aims at it
    {
        Log("[act] a leap with no target here: skipped");
        base[action + 72] = 0;  // as the game's own start of this: no leap set up
        ctx.r3.u64 = 0;
        return;
    }
    __imp__sub_820B84F8(ctx, base);
}

PPC_FUNC(sub_82120C08)
{
    uint32_t jacking = ctx.r3.u32, titan = ctx.r4.u32;
    if (!mp::actions::Enabled() || !mp::Online() || !Pointer(jacking) || !Pointer(titan))
    {
        __imp__sub_82120C08(ctx, base);
        return;
    }
    int player = PlayerOf(LoadBE32(jacking + JACKING_ACTOR));
    uint64_t name = mp::SessionName(titan);
    // Two players got on the same titan at once: the host's keeps it (Apply has the other half).
    if (player == 0 && mp::PlayerSlot(0) != 0 && g_titan[1] == titan && mp::PlayerSlot(1) == 0)
    {
        Log("[act] the host's player has that titan: not getting on it");
        return;
    }
    if (player == 0)
        SetRidden(player, titan);
    if (player == 0)
    {
        Record(JACK, uint32_t(name >> 32), uint32_t(name), 0, 0);  // the name before the game renames it
        if (mp::Trace())
            Log("[act] slot %u jacks %08X @%08X (own)", mp::PlayerSlot(0) + 1, LoadBE32(titan + 12), titan);
    }
    else if (player > 0 && g_following[mp::PlayerSlot(uint32_t(player))])
    {
        uint32_t& getting = g_gettingOn[mp::PlayerSlot(uint32_t(player))];
        if (getting != titan)
            return;  // on its machine's word, and on the titan it says
        getting = 0;
        __imp__sub_82120C08(ctx, base);
        return;
    }
    g_names[titan] = name;
    __imp__sub_82120C08(ctx, base);
}

// A character begins to wait for the one that leads its next move of two: (context, partner's, exit). The exit is kept
// and its script runs when the other one starts.
PPC_FUNC(sub_820A0888)
{
    uint32_t context = ctx.r3.u32, partner = ctx.r4.u32, exit = ctx.r5.u32;
    if (mp::Trace() && mp::Online() && Pointer(context) && Pointer(exit))
        Log("[act] %08X waits for %08X, exit %u (state %u, depth %d)", LoadBE32(LoadBE32(context + CONTEXT_ACTOR) + 12),
            Pointer(partner) ? LoadBE32(LoadBE32(partner + CONTEXT_ACTOR) + 12) : 0, Number(exit), LoadBE32(context + CONTEXT_SYNC), t_depth);
    if (!t_depth && mp::actions::Enabled() && mp::Online() && Pointer(context) && Pointer(exit))
        if (int player = PlayerOf(LoadBE32(context + CONTEXT_ACTOR)); player == 0)
        {
            if (uint32_t top = MountSync() ? TreeOf(exit) : 0)
                Record(WAIT, Number(exit), 0, LoadBE32(top + 8), LoadBE32(top + 12));
        }
        else if (player > 0 && g_following[mp::PlayerSlot(uint32_t(player))])
            return;  // its machine decides
    __imp__sub_820A0888(ctx, base);
}

// What a ridden titan does goes through here: riding is a move of two, which the titan leads.
PPC_FUNC(sub_820A0BE0)
{
    uint32_t context = ctx.r3.u32, node = ctx.r4.u32, exit = ctx.r5.u32;
    if (t_depth || !mp::actions::Enabled() || !mp::Online() || !Pointer(context) || !Pointer(node))
    {
        __imp__sub_820A0BE0(ctx, base);
        return;
    }
    uint32_t owner = LoadBE32(context + CONTEXT_ACTOR);
    g_contexts[owner] = context;
    Meet(node);
    int rider = RiderOf(owner);
    if (rider > 0 && g_following[mp::PlayerSlot(uint32_t(rider))])
        return;  // its machine decides
    uint32_t top = TreeOf(node);
    if (rider == 0 && top && MountSync())
    {
        Record(RIDE_NODE, Number(node), Pointer(exit) ? Number(exit) : 0, LoadBE32(top + 8), LoadBE32(top + 12));
        if (mp::Trace())
            Log("[act] slot %u titan node %u exit %u (own, riding)", mp::PlayerSlot(0) + 1, Number(node), Pointer(exit) ? Number(exit) : 0);
    }
    ++t_depth;
    __imp__sub_820A0BE0(ctx, base);
    --t_depth;
}

PPC_FUNC(sub_820A0FA0)
{
    uint32_t context = ctx.r3.u32, node = ctx.r4.u32, exit = ctx.r5.u32;
    mp::sim::Action(context, node, exit);
    if (t_depth || !mp::actions::Enabled() || !mp::Online() || !Pointer(context) || !Pointer(node))
    {
        __imp__sub_820A0FA0(ctx, base);
        return;
    }
    uint32_t owner = LoadBE32(context + CONTEXT_ACTOR);
    g_contexts[owner] = context;
    Meet(node);
    Meet(LoadBE32(context + CONTEXT_NODE));
    int player = PlayerOf(owner);
    uint32_t kind = NODE;
    if (player < 0)
    {
        player = RiderOf(owner);
        kind = TITAN_NODE;
    }
    if (player == 0 && exit)
    {
        uint32_t top = TreeOf(node);
        if (top && Pointer(exit) && TreeOf(exit) == top)
            Record(kind, Number(node), Number(exit), LoadBE32(top + 8), LoadBE32(top + 12));
        else
            Log("[act] node %08X exit %08X: not in one tree, not sent", node, exit);
        if (mp::Trace())
            Log("[act] slot %u node %u exit %u (own)", mp::PlayerSlot(0) + 1, Number(node), Number(exit));
    }
    else if (player > 0)
    {
        // Its machine decides. Until it has said anything (the level's start) this one decides too.
        if (exit && g_following[mp::PlayerSlot(uint32_t(player))])
            return;
    }
    else if (player < 0 && exit && Driven(owner) && !Grabbed(context))
        return;  // the host decides
    uint32_t from = LoadBE32(context + CONTEXT_NODE);
    ++t_depth;
    __imp__sub_820A0FA0(ctx, base);
    --t_depth;
    if (kind == TITAN_NODE)
        if (uint32_t top = TreeOf(node))
        {
            // The move that puts this machine's player on it (its exit's script starts the jack, so nobody was on it
            // when it began): after the JACK. Without it the copy stays stunned, with its rider hanging behind it.
            if (player < 0 && RiderOf(owner) == 0 && Pointer(exit) && MountSync())
            {
                player = 0;
                Record(TITAN_NODE, Number(node), Number(exit), LoadBE32(top + 8), LoadBE32(top + 12));
                if (mp::Trace())
                    Log("[act] slot %u titan node %u exit %u (own, getting on)", mp::PlayerSlot(0) + 1, Number(node), Number(exit));
            }
            Npc& npc = g_npcs[owner];
            npc.node = { npc.node.sequence + 1, Number(node), Pointer(exit) ? Number(exit) : 0, LoadBE32(top + 8), LoadBE32(top + 12) };
            npc.reached = LoadBE32(context + CONTEXT_NODE);
            npc.any = true;
            if (player < 0 && mp::actions::Reaction)
                mp::actions::Reaction(owner, npc.node);
        }
    static const bool npcTrace = getenv("CRASH_MP_NPC_TRACE") != nullptr;
    if (npcTrace && Pointer(owner) && (player < 0 || kind == TITAN_NODE))
    {
        uint32_t now = LoadBE32(context + CONTEXT_NODE);
        Log("[npc] t=%llu %08X @%08X rider %d node %u -> %u (asked %u, exit %u) sub %u state %u partner %08X", (unsigned long long)mp::NowMs(), LoadBE32(owner + 12), owner, player,
            Pointer(from) ? Number(from) : 0, Pointer(now) ? Number(now) : 0, Number(node), Pointer(exit) ? Number(exit) : 0,
            Pointer(LoadBE32(context + 76)) ? Number(LoadBE32(context + 76)) : 0, LoadBE32(context + CONTEXT_SYNC),
            Pointer(LoadBE32(context + CONTEXT_PARTNER)) ? LoadBE32(LoadBE32(context + CONTEXT_PARTNER) + CONTEXT_ACTOR) : 0);
    }
}

// Closing an opportunity (self:CloseOpportunity) that was never opened reads a null entry. A copy that takes a
// move from its machine has not always opened it (the conditions that would have, ran there), so skip it.
PPC_FUNC(sub_82128A30)
{
    if (mp::actions::Enabled() && mp::Online())
    {
        PPCContext call = ctx;
        call.r3.u64 = 0x8249D1D8;  // the open opportunities
        call.r4.u64 = 0x821275B0;
        call.r5.u64 = ctx.r4.u64;
        sub_82380760(call, base);
        if (!call.r3.u32)
            return;
    }
    __imp__sub_82128A30(ctx, base);
}

namespace mp::actions
{
    bool Enabled()
    {
        static const bool off = [] {
            const char* e = getenv("CRASH_MP_ACTIONS");
            return e && atoi(e) == 0;
        }();
        return !off;
    }

    void PlayerLeft(uint32_t slot)
    {
        if (slot >= MAX_PLAYERS)
            return;
        g_queue[slot].clear();
        g_received[slot] = 0;  // whoever takes its seat counts from 1
        g_following[slot] = false;
        g_wait[slot] = {};
        g_gettingOn[slot] = 0;
    }

    void Reset()
    {
        g_sent.clear();
        for (auto& queue : g_queue)
            queue.clear();
        std::fill(std::begin(g_following), std::end(g_following), false);
        std::fill(std::begin(g_titan), std::end(g_titan), 0u);
        std::fill(std::begin(g_wait), std::end(g_wait), Event{});
        std::fill(std::begin(g_gettingOn), std::end(g_gettingOn), 0u);
        g_contexts.clear();
        g_trees.clear();
        g_ejecting = 0;
        g_standing = g_lastNode = 0;
        g_npcs.clear();
        g_names.clear();
        g_fresh = false;
    }

    std::vector<uint8_t> Packet(uint32_t slot)
    {
        std::vector<uint8_t> out;
        uint64_t now = NowMs();
        if (g_sent.empty() || (!g_fresh && (now - g_lastSend < RESEND_MS || now - g_lastEvent > RESEND_FOR_MS)))
            return out;
        g_fresh = false;
        g_lastSend = now;
        Put(out, MAGIC);
        Put(out, slot);
        Put(out, uint32_t(g_sent.size()));
        for (const Event& e : g_sent)
            for (uint32_t v : { e.sequence, e.kind, e.a, e.b, e.check1, e.check2 })
                Put(out, v);
        return out;
    }

    void Receive(const uint8_t* data, size_t size, uint32_t ownSlot)
    {
        if (size < HEADER || Get(data) != MAGIC)
            return;
        uint32_t slot = Get(data + 4), count = Get(data + 8);
        if (slot >= MAX_PLAYERS || slot == ownSlot || count > KEPT || size < HEADER + count * EVENT)
            return;
        for (uint32_t i = 0; i < count; ++i)
        {
            const uint8_t* p = data + HEADER + i * EVENT;
            Event e{ Get(p), Get(p + 4), Get(p + 8), Get(p + 12), Get(p + 16), Get(p + 20) };
            if (e.sequence <= g_received[slot])
                continue;
            g_received[slot] = e.sequence;
            g_queue[slot].push_back(e);
        }
    }

    // One action a player a frame, in order: a move gets a frame before the next one replaces it.
    void Apply(PPCContext& ctx, uint8_t* base, const Game& game)
    {
        if (!Enabled())
            return;
        Dismounted();
        TraceRiders();
        if (uint32_t own = Actor(0); own && !g_titan[0])
            if (auto c = g_contexts.find(own); c != g_contexts.end() && LoadBE32(c->second + CONTEXT_ACTOR) == own && !LoadBE32(c->second + CONTEXT_SYNC))
            {
                uint32_t node = LoadBE32(c->second + CONTEXT_NODE);
                if (node != g_lastNode)
                    g_lastNode = node, g_lastNodeAt = mp::NowMs();
                else if (mp::NowMs() - g_lastNodeAt > 500)
                    g_standing = node;
            }
        for (uint32_t index = 1; index < MAX_PLAYERS; ++index)
        {
            uint32_t slot = PlayerSlot(index), actor = Actor(index);
            if (slot >= MAX_PLAYERS || !actor || g_queue[slot].empty())
                continue;
            Event e = g_queue[slot].front();
            PPCContext mount = ctx;
            auto finishMount = [&] {
                if (!g_gettingOn[slot])
                    return;
                g_gettingOn[slot] = 0;
                __imp__sub_82120C08(mount, base);
            };
            if (e.kind == WAIT)
            {
                g_queue[slot].pop_front();
                g_wait[slot] = e;
                if (g_queue[slot].empty())
                    continue;
                e = g_queue[slot].front();
            }
            if (e.kind == JACK)
            {
                g_queue[slot].pop_front();
                uint32_t titan = game.actor((uint64_t(e.a) << 32) | e.b), jacking = game.jacking(actor);
                if (!titan || !jacking)
                {
                    Log("[act] slot %u jacks %08X: not here (titan %08X, behaviour %08X)", slot + 1, e.b, titan, jacking);
                    continue;
                }
                // Both machines let their own player on a titan the other had just taken. The host's player keeps it.
                if (mp::PlayerSlot(0) == 0 && (g_titan[0] == titan || LoadBE32(TITANS) == titan))
                {
                    Log("[act] slot %u jacks %08X: the host's player has that titan, refused", slot + 1, e.b);
                    continue;
                }
                // The host's player has it and this machine's also got on: this one is thrown off first. The titan stays
                // this machine's while the game does that, then the host's jack is applied.
                if (slot == 0 && (g_ejecting == titan || g_titan[0] == titan || LoadBE32(TITANS) == titan))
                {
                    if (g_ejecting != titan)
                    {
                        g_queue[slot].push_front(e);
                        g_ejecting = titan;
                        g_ejectedAt = mp::NowMs();
                        if (uint32_t mine = game.jacking(Actor(0)))
                        {
                            Log("[act] the host's player has that titan: this one's player gets off it");
                            PPCContext off = ctx;
                            off.r3.u64 = mine;
                            sub_821212C8(off, base);
                            // The titan leads the move of two and will not end it: the player is put back on its feet.
                            auto rider = g_contexts.find(Actor(0));
                            if (rider != g_contexts.end() && LoadBE32(rider->second + CONTEXT_ACTOR) == Actor(0) && Pointer(g_standing))
                            {
                                Link(ctx, base, rider->second, 0, 0);
                                PPCContext stand = ctx;
                                stand.r3.u64 = rider->second;
                                stand.r4.u64 = g_standing;
                                stand.r5.u64 = 0;
                                ++t_depth;
                                __imp__sub_820A0FA0(stand, base);
                                --t_depth;
                            }
                        }
                        continue;
                    }
                    if (mp::NowMs() - g_ejectedAt < EJECT_MS)
                    {
                        g_queue[slot].push_front(e);
                        continue;
                    }
                    g_ejecting = 0;
                }
                if (mp::Trace())
                    Log("[act] slot %u jacks %08X @%08X (applied)", slot + 1, e.b, titan);
                // It was stunned where its player got on it; this copy's meter may be behind.
                game.stun(titan);
                SetRidden(int(index), titan);
                g_names[titan] = (uint64_t(e.a) << 32) | e.b;
                if (g_wait[slot].kind)
                    Pair(ctx, base, slot, actor, titan);
                mount.r3.u64 = jacking;
                mount.r4.u64 = titan;
                if (g_queue[slot].empty() || g_queue[slot].front().kind != TITAN_NODE)
                {
                    __imp__sub_82120C08(mount, base);
                    continue;
                }
                g_gettingOn[slot] = titan;  // in the titan's move that puts it on, the same action
                e = g_queue[slot].front();
            }
            const bool titanMove = e.kind == TITAN_NODE || e.kind == RIDE_NODE;
            uint32_t target = titanMove ? g_titan[index] : actor;
            auto context = g_contexts.find(target);
            if (context == g_contexts.end() || LoadBE32(context->second + CONTEXT_ACTOR) != target)
            {
                if (titanMove)
                {
                    g_queue[slot].pop_front();
                    Log("[act] slot %u titan node %u: no titan here", slot + 1, e.a);
                    finishMount();
                    continue;
                }
                if (g_queue[slot].size() > KEPT)
                    g_queue[slot].pop_front();
                continue;  // that copy's tree has not made a move here yet
            }
            // A character waiting in a two-character move has no animation to leave: replaying over it crashed.
            if (LoadBE32(context->second + CONTEXT_SYNC) == SYNC_WAITING)
            {
                if (g_queue[slot].size() > KEPT)
                    g_queue[slot].pop_front();
                finishMount();
                continue;
            }
            g_queue[slot].pop_front();
            Meet(LoadBE32(context->second + CONTEXT_NODE));
            uint32_t node = Find(e.check1, e.check2, e.a), exit = Find(e.check1, e.check2, e.b);
            if ((e.kind != NODE && !titanMove) || !node || (!exit && e.b))
            {
                Log("[act] slot %u node %u exit %u: not found here, ignored", slot + 1, e.a, e.b);
                finishMount();
                continue;
            }
            g_following[slot] = true;
            if (!titanMove && IsPair(node) && !LoadBE32(context->second + CONTEXT_PARTNER))
            {
                Log("[act] slot %u node %u: a move of two with no partner here, ignored", slot + 1, e.a);
                continue;
            }
            if (titanMove)
            {
                Npc& npc = g_npcs[target];
                npc.node = { npc.node.sequence + 1, e.a, e.b, e.check1, e.check2 };
                npc.any = true;
            }
            if (mp::Trace())
                Log("[act] slot %u %snode %u exit %u (applied)", slot + 1, titanMove ? "titan " : "", e.a, e.b);
            if (titanMove && (e.kind == RIDE_NODE || IsPair(node)) && !LoadBE32(context->second + CONTEXT_PARTNER))
            {
                // Without the link the game reads a null partner.
                if (!Pair(ctx, base, slot, actor, g_titan[index]))
                {
                    Log("[act] slot %u node %u: no partner here, ignored", slot + 1, e.a);
                    finishMount();
                    continue;
                }
            }
            PPCContext call = ctx;
            call.r3.u64 = context->second;
            call.r4.u64 = node;
            call.r5.u64 = exit;
            ++t_depth;
            t_replaying = true;
            (e.kind == RIDE_NODE ? __imp__sub_820A0BE0 : __imp__sub_820A0FA0)(call, base);
            t_replaying = false;
            --t_depth;
            finishMount();
        }
    }

    bool NodeOf(uint32_t actor, follow::Node& out)
    {
        auto it = g_npcs.find(actor);
        if (it == g_npcs.end() || !it->second.any)
            return false;
        out = it->second.node;
        return true;
    }

    void Free(uint32_t actor)
    {
        if (auto it = g_npcs.find(actor); it != g_npcs.end())
            it->second.drivenAt = 0, it->second.node.sequence = ~0u;  // the host's state again when it is driven again
    }

    bool InPair(uint32_t actor)
    {
        auto it = g_contexts.find(actor);
        return it != g_contexts.end() && LoadBE32(it->second + CONTEXT_ACTOR) == actor && LoadBE32(it->second + CONTEXT_SYNC) != 0;
    }

    void Forget(uint32_t actor)
    {
        g_npcs.erase(actor);
        g_names.erase(actor);
        g_contexts.erase(actor);
        for (uint32_t& titan : g_titan)
            if (titan == actor)
            {
                if (mp::Trace())
                    Log("[act] the titan %08X is gone", LoadBE32(actor + 12));
                titan = 0;
            }
    }

    void (*Reaction)(uint32_t actor, const follow::Node& node) = nullptr;

    void React(PPCContext& ctx, uint8_t* base, uint32_t actor, const follow::Node& wanted)
    {
        auto found = g_contexts.find(actor);
        if (!Enabled() || found == g_contexts.end() || LoadBE32(found->second + CONTEXT_ACTOR) != actor || ::RiderOf(actor) >= 0 ||
            LoadBE32(found->second + CONTEXT_SYNC) == SYNC_WAITING)
            return;
        uint32_t context = found->second;
        Meet(LoadBE32(context + CONTEXT_NODE));
        uint32_t node = Find(wanted.tree1, wanted.tree2, wanted.node), exit = wanted.exit ? Find(wanted.tree1, wanted.tree2, wanted.exit) : 0;
        if (!node || (IsPair(node) && !LoadBE32(context + CONTEXT_PARTNER)))
            return;
        PPCContext call = ctx;
        call.r3.u64 = context;
        call.r4.u64 = node;
        call.r5.u64 = exit;
        ++t_depth;
        __imp__sub_820A0FA0(call, base);
        --t_depth;
        Npc& npc = g_npcs[actor];
        npc.node = { npc.node.sequence + 1, wanted.node, wanted.exit, wanted.tree1, wanted.tree2 };
        npc.reached = LoadBE32(context + CONTEXT_NODE);
        npc.any = true;
        if (mp::Trace())
            Log("[act] %08X node %u exit %u (a client's hit)", LoadBE32(actor + 12), wanted.node, wanted.exit);
    }

    uint64_t RiddenName(uint32_t actor)
    {
        auto it = g_names.find(actor);
        return it == g_names.end() ? 0 : it->second;
    }

    uint32_t TitanOf(uint32_t index) { return index < MAX_PLAYERS ? g_titan[index] : 0; }
    int RiderOf(uint32_t titan) { return ::RiderOf(titan); }

    void Drive(PPCContext& ctx, uint8_t* base, uint32_t actor, const follow::Node& wanted)
    {
        static const bool off = [] {
            const char* e = getenv("CRASH_MP_NPC_NODES");
            return e && !strcmp(e, "0");
        }();
        if (off || !Enabled())
            return;
        uint64_t now = NowMs();
        auto found = g_contexts.find(actor);
        if (!wanted.sequence || found == g_contexts.end() || LoadBE32(found->second + CONTEXT_ACTOR) != actor)
            return;  // it has not made a move there, or here
        uint32_t context = found->second, current = LoadBE32(context + CONTEXT_NODE);
        if (Grabbed(context))
            return;  // the host does not know yet: its move would leave the player hanging
        Npc& npc = g_npcs[actor];
        bool begins = !npc.drivenAt || now - npc.drivenAt >= 500;
        npc.drivenAt = now;
        bool fresh = begins || npc.node.sequence != wanted.sequence;
        if (!fresh)
        {
            // The game's code moved it on by itself (no exit): back to the host's after a while.
            if (current == npc.reached)
                npc.wrongSince = 0;
            else if (!npc.wrongSince)
                npc.wrongSince = now;
            if (!npc.wrongSince || now - npc.wrongSince < 600)
                return;
        }
        if (LoadBE32(context + CONTEXT_SYNC) == SYNC_WAITING)
            return;
        Meet(current);
        uint32_t node = Find(wanted.tree1, wanted.tree2, wanted.node), exit = wanted.exit ? Find(wanted.tree1, wanted.tree2, wanted.exit) : 0;
        npc.node = wanted;
        npc.wrongSince = 0;
        npc.any = true;
        npc.reached = current;
        if (!node || (begins && node == current) || (IsPair(node) && !LoadBE32(context + CONTEXT_PARTNER)))
        {
            if (!node && mp::Trace())
                Log("[act] %08X node %u: not found here", LoadBE32(actor + 12), wanted.node);
            return;
        }
        PPCContext call = ctx;
        call.r3.u64 = context;
        call.r4.u64 = node;
        call.r5.u64 = exit;
        ++t_depth;
        __imp__sub_820A0FA0(call, base);
        --t_depth;
        npc.reached = LoadBE32(context + CONTEXT_NODE);
        if (mp::Trace())
            Log("[act] %08X node %u exit %u (host%s)", LoadBE32(actor + 12), wanted.node, wanted.exit, fresh ? "" : ", again");
    }
}

// A replayed move can put a copy in a move whose input is its partner's while this machine never linked the two:
// the movement vector is then null. Treated as "no movement" (places come from the snapshots anyway).
PPC_FUNC(sub_8238A588)
{
    if (!ctx.r4.u32 && mp::Online())
    {
        static const uint32_t zero = [&] {
            uint32_t at = GuestAlloc(16);
            for (uint32_t i = 0; at && i < 16; i += 4)
                PPC_STORE_U32(at + i, 0);
            return at;
        }();
        static bool once = false;
        if (!once)
            Log("[act] a move with no partner: no movement taken");
        once = true;
        ctx.r4.u64 = zero;
    }
    __imp__sub_8238A588(ctx, base);
}

// The clip for the node's value, or the one it had: a node entered by a replayed move can have neither (the game
// then read the null). Online, its first clip is taken.
PPC_FUNC(sub_8238A278)
{
    uint32_t node = ctx.r3.u32;
    __imp__sub_8238A278(ctx, base);
    if (ctx.r3.u32 || !node || !mp::Online() || LoadBE32(node + 124) == node + 60)
        return;
    static bool once = false;
    if (!once)
        Log("[act] a locomotion node with no clip for its speed: its first one taken");
    once = true;
    ctx.r3.u64 = LoadBE32(node + 60);
}

// The animation of the node just entered, by the conditions that led there: a replayed move can meet none of them
// (they held on the other machine), and the game read the null. Its first one then, or the one before.
PPC_FUNC(sub_820A0580)
{
    uint32_t context = ctx.r3.u32;
    if (!LoadBE32(context + 84) && mp::Online())
    {
        uint32_t clip = 0;
        uint32_t node = Pointer(LoadBE32(context + 76)) ? LoadBE32(context + 76) : LoadBE32(context + CONTEXT_NODE);
        for (int depth = 0; !clip && Pointer(node) && depth < 8; ++depth, node = LoadBE32(node + NODE_PARENT))
            if (uint32_t count = LoadBE32(node + 52), list = LoadBE32(node + 56); count && count < 256 && Pointer(list))
                clip = LoadBE32(list);
        if (!Pointer(clip))
            clip = LoadBE32(context + 96);
        if (mp::Trace())
            Log("[act] node %u of %08X has no clip here: %s", Number(LoadBE32(context + CONTEXT_NODE)),
                LoadBE32(LoadBE32(context + CONTEXT_ACTOR) + 12), Pointer(clip) ? "another taken" : "left");
        if (!Pointer(clip))
            return;
        StoreBE32(context + 84, clip);
    }
    __imp__sub_820A0580(ctx, base);
}

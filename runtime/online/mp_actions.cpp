// A character's action is a node of its fight tree, and every change of node goes through
// sub_820A0FA0(context, node, exit): context +16 the actor (a player's Crash has one), +72 the current node;
// the exit runs the script of the move. Where the nodes are in memory differs from machine to machine (and
// run to run), so they are sent as their tree and their number in it. A node: +8 / +12 name hashes, +16 its
// parent, +20 the children's count, +28 their array, +32 low half the number (file order). The trees hang
// from one root. Changes without an exit are made by the game's code, with state of its own (a jack's), so
// each machine makes those itself. Getting on a titan is sent apart: the titan's name, for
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
extern "C" PPC_FUNC(__imp__sub_82120C08);
extern "C" PPC_FUNC(__imp__sub_82128A30);
PPC_EXTERN_FUNC(sub_82380760);  // finds an entry of a game map (r3 map, r4 hash function, r5 key)

namespace
{
    constexpr uint32_t CONTEXT_ACTOR = 16, CONTEXT_NODE = 72, JACKING_ACTOR = 28;
    constexpr uint32_t NODE_PARENT = 16, NODE_COUNT = 20, NODE_CHILDREN = 28, NODE_NUMBER = 32;
    constexpr size_t KEPT = 32, EVENT = 24, HEADER = 12;  // the last KEPT go in every packet (lost ones)
    constexpr uint64_t RESEND_MS = 50, RESEND_FOR_MS = 1000;

    enum : uint32_t { NODE = 1, JACK = 2, TITAN_NODE = 3 };

    struct Event
    {
        // NODE / TITAN_NODE: the node's number, the exit's, the tree's name (two words). JACK: the titan's name
        // (high, low), 0, 0.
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
    uint32_t g_titan[mp::MAX_PLAYERS]{};                    // by player index here: the titan it got on last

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

    // Which player of this machine an actor is (-1 = none).
    int PlayerOf(uint32_t actor)
    {
        for (uint32_t i = 0; i < mp::MAX_PLAYERS; ++i)
            if (mp::PlayerCrash(i) && actor == Actor(i))
                return int(i);
        return -1;
    }

    uint32_t Number(uint32_t node) { return LoadBE32(node + NODE_NUMBER) & 0xFFFF; }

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

    // The player (index here) who got on that actor last, -1 = none.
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

PPC_FUNC(sub_82120C08)
{
    uint32_t jacking = ctx.r3.u32, titan = ctx.r4.u32;
    if (!mp::actions::Enabled() || !mp::Online() || !Pointer(jacking) || !Pointer(titan))
    {
        __imp__sub_82120C08(ctx, base);
        return;
    }
    int player = PlayerOf(LoadBE32(jacking + JACKING_ACTOR));
    if (player == 0)
        SetRidden(player, titan);
    if (player == 0)
    {
        Record(JACK, LoadBE32(titan + 8), LoadBE32(titan + 12), 0, 0);  // the name before the game renames it
        if (mp::Trace())
            Log("[act] slot %u jacks %08X (own)", mp::PlayerSlot(0) + 1, LoadBE32(titan + 12));
    }
    else if (player > 0 && g_following[mp::PlayerSlot(uint32_t(player))])
        return;  // on its machine's word, and on the titan it says
    __imp__sub_82120C08(ctx, base);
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
    ++t_depth;
    __imp__sub_820A0FA0(ctx, base);
    --t_depth;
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

    void Reset()
    {
        g_sent.clear();
        for (auto& queue : g_queue)
            queue.clear();
        std::fill(std::begin(g_following), std::end(g_following), false);
        std::fill(std::begin(g_titan), std::end(g_titan), 0u);
        g_contexts.clear();
        g_trees.clear();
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
        for (uint32_t index = 1; index < MAX_PLAYERS; ++index)
        {
            uint32_t slot = PlayerSlot(index), actor = Actor(index);
            if (slot >= MAX_PLAYERS || !actor || g_queue[slot].empty())
                continue;
            Event e = g_queue[slot].front();
            if (e.kind == JACK)
            {
                g_queue[slot].pop_front();
                uint32_t titan = game.actor((uint64_t(e.a) << 32) | e.b), jacking = game.jacking(actor);
                if (!titan || !jacking)
                {
                    Log("[act] slot %u jacks %08X: not here (titan %08X, behaviour %08X)", slot + 1, e.b, titan, jacking);
                    continue;
                }
                if (mp::Trace())
                    Log("[act] slot %u jacks %08X (applied)", slot + 1, e.b);
                SetRidden(int(index), titan);
                PPCContext call = ctx;
                call.r3.u64 = jacking;
                call.r4.u64 = titan;
                __imp__sub_82120C08(call, base);
                continue;
            }
            uint32_t target = e.kind == TITAN_NODE ? g_titan[index] : actor;
            auto context = g_contexts.find(target);
            if (context == g_contexts.end() || LoadBE32(context->second + CONTEXT_ACTOR) != target)
            {
                if (e.kind == TITAN_NODE)
                {
                    g_queue[slot].pop_front();
                    Log("[act] slot %u titan node %u: no titan here", slot + 1, e.a);
                    continue;
                }
                if (g_queue[slot].size() > KEPT)
                    g_queue[slot].pop_front();
                continue;  // that copy's tree has not made a move here yet
            }
            g_queue[slot].pop_front();
            Meet(LoadBE32(context->second + CONTEXT_NODE));
            uint32_t node = Find(e.check1, e.check2, e.a), exit = Find(e.check1, e.check2, e.b);
            if ((e.kind != NODE && e.kind != TITAN_NODE) || !node || !exit)
            {
                Log("[act] slot %u node %u exit %u: not found here, ignored", slot + 1, e.a, e.b);
                continue;
            }
            g_following[slot] = true;
            if (mp::Trace())
                Log("[act] slot %u node %u exit %u (applied)", slot + 1, e.a, e.b);
            PPCContext call = ctx;
            call.r3.u64 = context->second;
            call.r4.u64 = node;
            call.r5.u64 = exit;
            ++t_depth;
            __imp__sub_820A0FA0(call, base);
            --t_depth;
        }
    }
}

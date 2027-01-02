#pragma once
// Online: the players' actions (docs/internals/multiplayer.md, "Syncing the players' actions"). Each machine
// decides its own player's moves; the others repeat them on their copy of that player instead of deciding by
// themselves. Everything here runs on the game thread.

#include "mp_follow.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

struct PPCContext;

namespace mp::actions
{
    constexpr uint32_t MAGIC = 0x434D4131;  // "CMA1"

    bool Enabled();  // CRASH_MP_ACTIONS=0 turns it off
    void PlayerLeft(uint32_t slot);
    void Reset();    // a new level: nothing queued, the copies decide by themselves until events come
    // A packet of this player's last actions, empty when there is nothing to send now.
    std::vector<uint8_t> Packet(uint32_t slot);
    void Receive(const uint8_t* data, size_t size, uint32_t ownSlot);
    struct Game  // what Apply needs from the network's view of the level
    {
        std::function<uint32_t(uint64_t name)> actor;   // the actor of that name (0 = none)
        std::function<uint32_t(uint32_t actor)> jacking;  // its CJackingBehaviour (0 = none)
        std::function<void(uint32_t titan)> stun;         // empties its stun meter: it falls stunned here too
    };
    void Apply(PPCContext& ctx, uint8_t* base, const Game& game);  // the others' queued actions, on their copies

    // The enemies and titans nobody rides. The host's change node by its own AI (NodeOf: the last change); a
    // client's take the host's changes (Drive) and none of their own while they do, unless freed (Free: this
    // machine's player just hit it, it is dying).
    bool NodeOf(uint32_t actor, follow::Node& out);
    void Drive(PPCContext& ctx, uint8_t* base, uint32_t actor, const follow::Node& node);
    void Free(uint32_t actor);
    bool InPair(uint32_t actor);  // it takes part in a move of two: the one that leads places it
    // A client's own player hit one: how it took it goes to the host (Reaction, set by mp_net.cpp), which plays it on
    // its own (React). Without it an enemy a client hit went on attacking on the host.
    extern void (*Reaction)(uint32_t actor, const follow::Node& node);
    void React(PPCContext& ctx, uint8_t* base, uint32_t actor, const follow::Node& node);
    // The game renames a titan when a player gets on, by the player's number, which is not the same on every machine:
    // its name in the session stays (0 = never ridden).
    uint64_t RiddenName(uint32_t actor);
    void Forget(uint32_t actor);          // it is being deleted
    uint32_t TitanOf(uint32_t index);     // the titan that player (index here) rides, or 0
    int RiderOf(uint32_t titan);          // the player (index here) riding it, or -1
}

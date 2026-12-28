#pragma once
// Online: the players' actions (docs/internals/multiplayer.md, "Syncing the players' actions"). Each machine
// decides its own player's moves; the others repeat them on their copy of that player instead of deciding by
// themselves. Everything here runs on the game thread.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

struct PPCContext;

namespace mp::actions
{
    constexpr uint32_t MAGIC = 0x434D4131;  // "CMA1"

    bool Enabled();  // CRASH_MP_ACTIONS=0 turns it off
    void Reset();    // a new level: nothing queued, the copies decide by themselves until events come
    // A packet of this player's last actions, empty when there is nothing to send now.
    std::vector<uint8_t> Packet(uint32_t slot);
    void Receive(const uint8_t* data, size_t size, uint32_t ownSlot);
    struct Game  // what Apply needs from the network's view of the level
    {
        std::function<uint32_t(uint64_t name)> actor;   // the actor of that name (0 = none)
        std::function<uint32_t(uint32_t actor)> jacking;  // its CJackingBehaviour (0 = none)
    };
    void Apply(PPCContext& ctx, uint8_t* base, const Game& game);  // the others' queued actions, on their copies
}

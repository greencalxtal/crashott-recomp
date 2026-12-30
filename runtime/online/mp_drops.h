#pragma once

#include <ppc_config.h>
#include "../cpu/ppc_registers.h"

#include <cstddef>
#include <cstdint>
#include <vector>

// Loose items (mojo, health, extra life, free jack, multiplier) that enemies and breakables drop: only the host rolls
// and creates them. It tells the clients each one (template, name, place, launch); a client's own spawner makes
// nothing and the client creates the host's item with the host's name, so pickups and removals match by name.
// Level items and objective spawns are not touched (same names on both machines / replayed with the objectives).
namespace mp::drops
{
    // host -> client: one dropped item (mp_drops.cpp: Encode).
    constexpr uint8_t EVENT_DROP = 28;

    // What mp_net.cpp knows, given every tick (the hooks run inside the game, without it).
    struct Link
    {
        bool host = false, client = false;
        uint32_t players = 0;
        uint32_t mySlot = 0;
        uint32_t level = 0;       // this machine's level (as mp_net numbers them)
        bool elsewhere = false;   // client: the host is in another level
        uint32_t inPlay = 0;      // host: bit k = the player of slot k is in this level
        std::vector<uint32_t> (*actors)() = nullptr;
        uint64_t (*name)(uint32_t actor) = nullptr;
        uint32_t (*playerActor)(uint32_t index) = nullptr;  // by game player index
    };

    bool Enabled();  // CRASH_MP_DROPS=0: each machine drops its own, as before

    // Game thread, after the actors' update, in a level: a client creates what it was told; a host tells a player that
    // just came into the level what lies around.
    void Tick(PPCContext& ctx, uint8_t* base, const Link& link);
    void Receive(const uint8_t* data, size_t size);  // client: EVENT_DROP

    // The game made a generated object (sub_821363E8): template = its name's guest string, matrix = its place.
    void Created(uint8_t* base, uint32_t templateName, uint32_t matrix, uint32_t actor);
    void Gone(uint64_t name);      // host: its item was deleted. client: the host's item is gone.
    void PickedUp(uint64_t name);  // client: its own player took it
    bool Knows(uint64_t name);     // client: a drop of the host's (not to be paired with another item)
    // Client: names the host's digest has and this machine does not; a drop missing for a few digests is made again.
    void Missing(const std::vector<uint64_t>& names);

    void NewLevel(uint32_t level);
    void PlayerLeft(uint32_t slot);
    void SessionReset();
}

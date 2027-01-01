#pragma once

#include <ppc_config.h>
#include "../cpu/ppc_registers.h"

#include <cstddef>
#include <cstdint>
#include <vector>

// Loose items (mojo, health, extra life, free jack, multiplier) that enemies and breakables drop: only the host rolls
// and creates them. Each player that comes into a level is first told that (a 1-byte EVENT_DROP); from then on that
// client's own spawner makes nothing, and it creates the host's item with the host's name, so pickups and removals
// match by name. Level items and objective spawns are not touched (same names on both machines / replayed with them).
namespace mp::drops
{
    // host -> client: one dropped item (mp_drops.cpp: Encode), or a single byte 1 = the host makes the drops.
    constexpr uint8_t EVENT_DROP = 28;
    // A drop's touch counts for one player. client -> host: u64 name, its own player's touch was accepted first.
    constexpr uint8_t EVENT_CLAIM = 29;
    // host -> clients: u64 name, u8 winner slot. Sent once per drop; a claimant that lost is told again.
    constexpr uint8_t EVENT_TAKEN = 30;
    // host -> clients: u32 level, u64 name, u8 state (3 = at rest, 6 = blinking), f32 time (its state's clock), 3 f32
    // place. Sent once when a drop comes to rest and once when it starts blinking; a late client gets the last one.
    constexpr uint8_t EVENT_DROP_STATE = 31;

    // What mp_net.cpp knows, given every tick (the hooks run inside the game, without it).
    struct Link
    {
        bool host = false, client = false;
        uint32_t players = 0;
        uint32_t mySlot = 0;
        uint32_t level = 0;       // this machine's level (as mp_net numbers them)
        bool elsewhere = false;   // client: the host is in another level
        uint32_t inPlay = 0;      // host: bit k = the player of slot k is on foot in this level
        uint32_t here = 0;        // host: bit k = the machine of slot k has this level up (knocked out or not)
        std::vector<uint32_t> (*actors)() = nullptr;
        uint64_t (*name)(uint32_t actor) = nullptr;
        uint32_t (*playerActor)(uint32_t index) = nullptr;  // by game player index
        // Moves the item onto a player (by game index), false while it or the player is not there yet; and cuts it
        // from its flight (its removal, as a client's collectable that the host lacks).
        bool (*bring)(PPCContext& ctx, uint8_t* base, uint64_t name, uint32_t playerIndex) = nullptr;
        void (*remove)(uint64_t name) = nullptr;
        // Puts the item at that place through its physics (as the host's collectables are moved).
        bool (*place)(PPCContext& ctx, uint8_t* base, uint64_t name, float x, float y, float z) = nullptr;
    };

    bool Enabled();  // CRASH_MP_DROPS=0: each machine drops its own, as before

    // Game thread, after the actors' update, in a level: a client creates what it was told; a host announces itself to
    // a player that just came into the level and tells it what lies around.
    void Tick(PPCContext& ctx, uint8_t* base, const Link& link);
    void Receive(const uint8_t* data, size_t size);  // client: EVENT_DROP (1 byte: the host makes the drops)
    void ReceiveClaim(uint32_t slot, const uint8_t* data, size_t size);  // host: EVENT_CLAIM from that slot
    void ReceiveTaken(const uint8_t* data, size_t size);                 // client: EVENT_TAKEN
    void ReceiveState(const uint8_t* data, size_t size);                 // client: EVENT_DROP_STATE

    // The game made a generated object (sub_821363E8): template = its name's guest string, matrix = its place.
    void Created(uint8_t* base, uint32_t templateName, uint32_t matrix, uint32_t actor);
    void Gone(uint64_t name);      // host: its item was deleted. client: the host's item is gone.
    void PickedUp(uint64_t name);  // client: its own player took it
    // client: a drop this machine's player never touched (it can vanish next to it, flying into another's copy)
    bool NotMine(uint64_t name);
    bool Knows(uint64_t name);     // client: a drop of the host's (not to be paired with another item)
    // Client: names the host's digest has and this machine does not; a drop missing for a few digests is made again.
    void Missing(const std::vector<uint64_t>& names);

    void NewLevel(uint32_t level);
    // A level was loaded, also the same one again (restart, checkpoint).
    void Reloaded();
    void PlayerLeft(uint32_t slot);
    void SessionReset();
}

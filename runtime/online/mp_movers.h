#pragma once

#include <ppc_config.h>
#include "../cpu/ppc_registers.h"

#include <cstddef>
#include <cstdint>

// The moving pieces (CPathFollowingBehaviour, sub_8212B080: the breaking platforms, L4_E2 and L4_E4 mechanisms). Each
// machine runs its own clock for a piece from the level's start, so they drift apart. The host tells its state of each
// piece (EVENT_MOVERS, every 500 ms); a client scales its own time step toward the host's clock and, when the drift is
// too big or the piece is on another step for a while, copies the host's state and moves the piece to the host's place.
// CRASH_MP_MOVERS=0 turns it off (each machine runs its pieces as before).
namespace mp::movers
{
    // host -> clients: u32 level, u8 count, then count records (mp_movers.cpp: PutRecord), at most 10 per event.
    constexpr uint8_t EVENT_MOVERS = 35;

    // What mp_net.cpp knows, given every tick (the hooks run inside the game, without it).
    struct Link
    {
        bool host = false, client = false;
        uint32_t players = 0;
        uint32_t mySlot = 0;
        uint32_t level = 0;
        uint32_t inPlay = 0;  // host: bit k = the player of slot k is in this level
        uint64_t (*name)(uint32_t actor) = nullptr;
    };

    bool Enabled();

    // Around sub_8212B080 (this = r3 the behaviour, actor = r4, f1 = the time step). Before the original: a client may
    // change ctx.f1 or copy the host's state of the piece. After it: the host keeps the piece's state.
    void Before(PPCContext& ctx, uint8_t* base, const Link& link, uint32_t self, uint32_t actor);
    void After(uint8_t* base, const Link& link, uint32_t self, uint32_t actor);

    // Game thread, in a level: the host sends the pieces' states (every 500 ms).
    void Tick(const Link& link);
    void Receive(const uint8_t* data, size_t size);  // client: EVENT_MOVERS

    void NewLevel(uint32_t level);
    void Reloaded();  // a level was loaded, also the same one again
    void SessionReset();
}

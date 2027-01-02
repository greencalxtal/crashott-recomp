#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// The breakables that cycle on their own (their CStatePropBehaviour: 4 stages, each with its frames, then back to stage
// 0). Each machine runs its own clock for a breakable from the level's load, so a client that loads later sees them
// out of phase. The host tells each cycling breakable's stage and frame (EVENT_PROPS, every 250 ms, only when the frame
// changed) and the longest frame it has seen in each stage; a client moves its own breakable to the host's frame, or to
// the end of its stage when the stages differ. CRASH_MP_PROPS=0 turns it off (each machine runs its breakables as before).
namespace mp::props
{
    // host -> clients: u32 level, u8 count, then count records (mp_props.cpp: PutRecord), at most 30 per event.
    constexpr uint8_t EVENT_PROPS = 37;

    // What mp_net.cpp knows, given every tick (the hooks run inside the game, without it).
    struct Link
    {
        bool host = false, client = false;
        uint32_t players = 0;
        uint32_t mySlot = 0;
        uint32_t level = 0;
        uint32_t inPlay = 0;  // host: bit k = the player of slot k is in this level
        std::vector<uint32_t> (*actors)() = nullptr;
        uint64_t (*name)(uint32_t actor) = nullptr;
    };

    bool Enabled();

    // Game thread, in a level: the host reads and sends the cycling breakables; a client puts the host's phase in.
    void Tick(const Link& link);
    void Receive(const uint8_t* data, size_t size);  // client: EVENT_PROPS

    void NewLevel(uint32_t level);
    void Reloaded();  // a level was loaded, also the same one again
    void SessionReset();
}

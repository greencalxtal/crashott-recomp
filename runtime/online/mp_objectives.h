#pragma once

// Online: the host decides when each level objective advances and the clients follow (docs/internals/
// online-drops-study.md). An objective is a list of steps: requirements (waits) and actions. The host runs
// them as the game does and sends every step it executes; a client executes a step only when the host has.
// The whole level's log goes to a client that says it is ready, so one that loads late catches up.
// CRASH_MP_OBJECTIVE_SYNC=0 turns it off. CRASH_MP_OBJECTIVE_PROBE=1 logs every objective's step changes.

#include <cstddef>
#include <cstdint>

namespace mp::objectives
{
    // Message types on the reliable stream (mp::net::SendEvent).
    constexpr uint8_t EVENT_READY = 1;  // client -> host: a level was loaded
    constexpr uint8_t EVENT_BEGIN = 2;  // host -> client: the log of this level follows from its start
    constexpr uint8_t EVENT_STEPS = 3;  // host -> client: executed steps, 10 bytes each (u64 name, u16 index)

    // A level is being loaded (game thread).
    void LevelLoaded();
    // The session's role or slot changed, or (PlayerLeft) a player is gone (game thread).
    void SessionChanged();
    void PlayerLeft(uint32_t slot);
    void OnEvent(uint32_t fromSlot, uint8_t type, const uint8_t* data, size_t size);
    // Once per frame on the game thread: sends what is new.
    void Tick();
}

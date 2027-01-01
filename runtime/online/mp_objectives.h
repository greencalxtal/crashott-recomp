#pragma once

// Online: the host decides when each level objective advances and the clients follow (docs/internals/
// online-drops-study.md). An objective is a list of steps: requirements (waits) and actions. The host runs
// them as the game does and sends every step it executes; a client executes a step only when the host has.
// The whole level's log goes to a client that says it is ready, so one that loads late catches up.
// CRASH_MP_OBJECTIVE_SYNC=0 turns it off. CRASH_MP_OBJECTIVE_PROBE=1 logs every objective's step changes.

#include <cstddef>
#include <cstdint>

struct PPCContext;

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
    // A client is running a step the host ran: a player number in it is the host's numbering (player 1 = slot 0),
    // not this machine's.
    bool Following();

    // Once per frame on the game thread: sends what is new.
    void Tick();

    // Host: the player (game index) is knocked out right now. Defined in mp_players.cpp.
    bool ResetHeld(uint32_t index);

    // For the test director (mp_test.h). Steps executed here so far; logs where every objective is (checkpoints).
    uint64_t StepsRun();
    void Dump(const char* checkpoint);
    int StepsOf(uint64_t objective);  // steps that objective has run here; -1 if it is not running

    // A story wait (trigger, group, jack...) an objective of the host is blocked on.
    struct StoryWait
    {
        uint64_t objective = 0;
        uint32_t step = 0, check = 0, tries = 0;  // tries: times this same wait was handed out before
        bool hasPosition = false;                 // a trigger volume's centre
        float pos[3]{};
    };
    // Fights to finish come first, then jacks, trigger volumes, interactions and the rest; within each, the
    // objectives in the order the level made them (its path). A wait already handed out 3 times is left alone.
    bool NextWait(PPCContext& ctx, uint8_t* base, const float* from, StoryWait& wait);
    void Force(uint64_t objective);  // that wait is met at its next update
}

#pragma once
// Repeatable simulation (docs/internals/multiplayer.md, "Lockstep"): a fixed step, a clock that
// counts steps and seeded random generators, so that two machines given the same pads stay equal.
// CRASH_SIM=1 turns it on; it is also the test bench: it plays both pads by step and writes
// what every actor did on each step to <CRASH_SCREENSHOT_DIR>/sim_state.txt (tools/sim_compare.py).

#include <cstdint>

struct PPCContext;

namespace mp::sim
{
    bool Enabled();
    // The game has created a thread (ExCreateThread): the ones that load in the background are waited for.
    void NoteThread(uint32_t kthread, uint32_t start, uint32_t context);
    uint64_t Ms();  // the updates run so far, as milliseconds
    int Step();  // the step being simulated, -1 before counting starts (the dev Lua's "@sim+<s>" times)
    void Action(uint32_t context, uint32_t node, uint32_t exit);  // a character changes move (mp_actions.cpp's hook)
    void Pad(uint32_t user, void* gamepad);  // the test's pads, once counting has started

    // CRASH_SIM_CAMERAS=1: a second game camera for player 2 (camera/free_camera.cpp's hooks call these).
    void CameraBegin(uint8_t* base, uint32_t behaviour);  // before a camera behaviour's update
    void CameraEnd(uint8_t* base, uint32_t behaviour, uint32_t phase);
    void NoteInput(uint32_t input, uint32_t actor);    // a character's input, and whose it is
    bool StickBegin(uint8_t* base, uint32_t input);    // player 2's stick turns by its camera
    void StickEnd(uint8_t* base);
}

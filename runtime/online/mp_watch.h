#pragma once

// What this machine shows, written frame by frame for tools/mp_state.py, which joins it with the other machine's.
// Only with an online test running (CRASH_MP_TEST) or CRASH_MP_WATCH=1: state_<host|client>.tsv in the run's folder
// (CRASH_SCREENSHOT_DIR). The rows are described in tools/mp_state.py.
//
// SetFault (the director's "fault client <name>", tests of the tests): this machine shows something wrong on purpose,
// which the detector of that kind has to report. lift, twitch, turn, freeze, glasses, seat: the picture; node, vanish,
// late: the rows only; any other name: nothing.

#include <cstdint>
#include <string>

struct PPCContext;

namespace mp::watch
{
    bool Active();
    void Begin(uint8_t* base);  // first thing in NetTick: takes the last frame's fault back
    void End(PPCContext& ctx, uint8_t* base);  // last thing in NetTick: the transforms are what is drawn
    void Hit(uint32_t victim, uint32_t attacker, float delta, bool applied);  // from mp::Hitpoints
    void Mark(const std::string& text);  // the director's steps
    void SetFault(const std::string& name);
}

#pragma once
// The clock that asks the game's audio renderer for frames (kernel/audio_imports.cpp). It runs at the sound
// card's pace; the repeatable simulation (online/mp_sim.h) takes it over, so that sounds end on the same
// step on every machine.

#include <cstdint>

namespace audio
{
    void StepClockTo(uint64_t frames);  // from now on, only this many frames (256 samples) since the takeover
    bool StepClockCaughtUp();           // all of them have been asked for
}

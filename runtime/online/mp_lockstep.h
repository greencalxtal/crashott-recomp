#pragma once
// Lockstep over the network (docs/internals/multiplayer.md, "Lockstep"): both machines run the same
// simulation (mp_sim.h) and only the pads travel. The host is player 1, the guest player 2; every step waits
// for both pads. Every so often each side sends a checksum of the actors, to notice if they stop being equal.
//
//   CRASH_LOCKSTEP=host|join      CRASH_LOCKSTEP_PORT=<host's UDP port, 47900>
//   CRASH_LOCKSTEP_PEER=<ip:port of the host, for join; 127.0.0.1:47900>
//   CRASH_LOCKSTEP_DELAY=<steps between a pad and its effect, 6 = 100 ms; the host's counts>
//   CRASH_LOCKSTEP_LAG / _JITTER=<ms> / _LOSS=<percent>: a bad connection, for tests (applied to what is sent)

#include "../kernel/xinput_types.h"

#include <cstdint>

namespace mp::lockstep
{
    bool Enabled();
    int Player();  // 0: the host's, 1: the guest's
    int Delay();   // the host's, once WaitForPeer has returned
    // Before counting starts: both sides are in the level. Blocks until the other one is (2 minutes at most).
    bool WaitForPeer();
    // `local` is what this player presses now; it takes effect Delay() steps later on both machines. Fills the
    // two pads of `step`, waiting for the other's (10 s, then the connection is given up).
    void Exchange(int step, const XINPUT_GAMEPAD& local, XINPUT_GAMEPAD (&pads)[2]);
    void Checksum(int step, uint32_t sum);  // every side the same steps
}

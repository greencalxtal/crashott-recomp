#pragma once

// Friendly fire: with it off, a player's damage to another player (or to the titan another player rides) is 0.
// Applied in dev_cheats.cpp's hook of CDamageableBehaviour::AdjustHitpoints (sub_82110448), damage only.
// Online the host's rule counts (mp::HostFriendlyFire, EVENT_RULES); see docs/internals/multiplayer.md.

#include <cstdint>

namespace friendly
{
    // The rule on this machine: the host's on a client that has it, else CRASH_FRIENDLY_FIRE (not "0" = on),
    // else settings::Get().friendlyFire. Never changes the settings.
    bool Allowed();
    // True if a hit of `delta` (< 0) by `damager` (r5, an actor or 0) on `damageable` must be dropped.
    bool Blocks(uint32_t damageable, uint32_t damager, double delta);
}

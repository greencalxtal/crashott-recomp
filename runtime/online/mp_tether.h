#pragma once

// Phase 2 of docs/internals/online-roadmap.md: the maximum distance between online players ("the tether").
// When the client's player is farther than the limit from the host's player, the client sees "VUELVE"
// (come back) with a countdown, and the host sees a notice. If the client gets back (with a margin, so it does
// not flicker) the countdown is cancelled. At zero the client's player is put next to the host's.
//
//   CRASH_MP_MAX_DISTANCE=<units>  the limit (default 120); 0 = off
//
// Durations are milliseconds of game time (mp::GameMs: the clock that stops with the game), never frames.
// Not counted during: the first 5 s of a level, cutscenes, loading (no level), a menu over the game (pause),
// and while the client's player is knocked out or not on foot.
//
// Game thread: Tick (once per frame, from the client's net tick) and OnEvent. Render thread: DrawHud.
// The game thread and the render thread share only atomics.

#include <cstddef>
#include <cstdint>

struct PPCContext;

namespace mp::tether
{
    // Message type on the reliable stream (mp::net::SendEvent). Client -> host: u8 state (below).
    constexpr uint8_t EVENT_TETHER = 27;
    constexpr uint8_t STATE_AWAY = 1;       // the client's player is too far: the countdown started
    constexpr uint8_t STATE_BACK = 0;       // it came back: cancelled
    constexpr uint8_t STATE_RETURNED = 2;   // the countdown ran out: the player was put next to the host

    // The limit in units (CRASH_MP_MAX_DISTANCE, default 120); 0 = off.
    float Limit();

    // Game thread, once per frame, on a client in a session. `myIndex` is this client's player index
    // (mp::PlayerCrash numbering), `host` and `mine` are the two players' positions. Returns true on the frame
    // the countdown ends: the caller must now move the player to Target(). Sends STATE_* to the host itself.
    bool Tick(uint32_t myIndex, const float host[3], const float mine[3]);
    // Where the client's player goes when the countdown ends: next to the host's player.
    void Target(const float host[3], float out[3]);

    // Game thread: a message from a client (host role). `fromSlot` is the sender's slot.
    void OnEvent(uint32_t fromSlot, uint8_t type, const uint8_t* data, size_t size);
    // Game thread: a player left the session, or the level ended: forgets everything about it.
    void Reset();

    // Render thread, once per presented frame: draws the notice over the game (nothing when there is none).
    // Called from mp::menu::Draw when no menu screen is over the game.
    void DrawHud(uint32_t width, uint32_t height);
}

#pragma once

// Temporary power-ups on a player (the golden mask's "freejack": the blue leg, sub_821529A0). Each machine
// sends its own player's power-up when the game starts it, with the time left, and the other machines give
// the same power-up to that player's Crash for the same time. Times are milliseconds on the wire.
// Reliable stream: type EVENT_POWERUP (mp::net::SendEvent). Payload, 5 bytes: u8 the player's slot, u32
// big-endian the time left in ms. A client sends it to the host; the host forwards it to the other clients.

#include <cstddef>
#include <cstdint>

struct PPCContext;

namespace mp::powerup
{
    constexpr uint8_t EVENT_POWERUP = 26;
    constexpr size_t PAYLOAD = 5;
    // The game's timer: Crash +260, a float. Read as seconds (the game sets it to 12 for the freejack).
    constexpr uint32_t TIMER_OFFSET = 260;
    // While a power-up runs, the owner sends its time left again this often (keeps the copies in step).
    constexpr uint64_t RESYNC_MS = 1000;

    // This machine's place in the session, from mp_net.cpp (the same values it uses for SendEvent).
    struct Route
    {
        uint32_t mySlot = 0;   // the slot this machine plays (0 = the host)
        uint32_t players = 1;  // players in the session
        bool host = false;     // the host forwards a client's power-up to the other clients
    };

    // Game thread, every frame, online only: applies the remote power-ups received since the last call
    // and sends this machine's player's power-up when the game starts one or it is due for a resync.
    void Tick(PPCContext& ctx, uint8_t* base, const Route& route);

    // Game thread, from ReceiveEvents for type EVENT_POWERUP. `from` is the sender's slot. The power-up
    // is applied by the next Tick; the host forwards it to the other clients.
    void Receive(const Route& route, uint32_t from, const uint8_t* data, size_t size);
}

#pragma once
// Network protocol types for the hybrid host-authoritative model (docs/internals/online-hybrid-plan.md).
// Kept separate so lockstep code can remain untouched while the new path is built.

#include <cstdint>

namespace mp::proto
{
    constexpr uint32_t MAGIC = 0x31484D50;  // "PMH1" (P M H 1) - multiplayer hybrid v1
    constexpr int MAX_PLAYERS = 4;
    constexpr int MAX_INPUTS = 32;          // recent inputs resent per packet
    constexpr int MAX_ENTITIES = 64;        // snapshot entities per packet (chunked)

    enum class Channel : uint8_t
    {
        Unreliable = 0,  // snapshots / input bundles (latest wins)
        Reliable = 1,    // events / resync (acked, ordered)
    };

    enum class Msg : uint8_t
    {
        Hello = 1,
        HelloAck = 2,
        Input = 10,
        Snapshot = 20,
        Event = 30,
        Ack = 40,
        ResyncRequest = 50,
        Resync = 51,
        SyncCheck = 60, // rolling state hash for desync detection (Riders-style)
        WorldDigest = 70, // host: every actor's name + hitpoints, in chunks (diagnostic desync report, mp_net.cpp)
    };

    struct Header
    {
        uint32_t magic;
        uint8_t version;
        Channel channel;
        Msg msg;
        uint8_t playerSlot;   // sender slot (0-3), 0 = host
        uint32_t seq;
        uint32_t ack;
        uint32_t ackBits;     // bit i acks seq-1-i
        uint32_t tick;
    };

    struct InputSample
    {
        uint32_t tick;
        uint16_t buttons;
        int16_t lx;
        int16_t ly;
        int16_t rx;
        int16_t ry;
    };

    struct PlayerState
    {
        uint8_t slot;
        uint8_t flags;        // on foot / mounted / dead / etc.
        uint16_t anim;
        uint32_t actorNameHi;
        uint32_t actorNameLo;
        uint32_t mountNameHi;
        uint32_t mountNameLo;
        float pos[3];
        float rot[4];
        float vel[3];
    };
}

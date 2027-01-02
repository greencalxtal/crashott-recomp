#pragma once

// Online test director (docs/internals/online-testing.md). CRASH_MP_TEST=<scenario file> on both machines: the
// host runs the file's commands one by one (a client's actions are sent to the client), and at every checkpoint
// both log their world, which tools/mp_test.py compares. Without that variable nothing here runs.

#include "mp_proto.h"
#include "../kernel/xinput_types.h"

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

struct PPCContext;
// xinput_types.h, not a forward declaration: on Windows the type is <xinput.h>'s typedef of _XINPUT_GAMEPAD.

namespace mp::test
{
    constexpr uint8_t EVENT_HELLO = 32;    // client -> host: in the level and following
    constexpr uint8_t EVENT_COMMAND = 33;  // host -> client: u32 id, then the command's text
    constexpr uint8_t EVENT_RESULT = 34;   // client -> host: u32 id, u8 ok, then a detail

    bool Active();
    void Tick(PPCContext& ctx, uint8_t* base);  // game thread, once per frame
    void OnEvent(uint32_t fromSlot, uint8_t type, const uint8_t* data, size_t size);
    void Pad(XINPUT_GAMEPAD& pad);  // this machine's pad, with what the scenario presses
    uint16_t MenuPad();             // the buttons it presses, for the runtime's own screens (mp_menu)
    void LevelLoaded();
}

// What the director needs from the net code (mp_net.cpp).
namespace mp::testapi
{
    struct Actor
    {
        uint32_t actor = 0;
        uint64_t name = 0, raw = 0;  // in the session, and as this machine numbered it
        uint32_t kind = 0;           // its controller's vtable
        float pos[3]{};
        float hitpoints = -1;
    };
    std::vector<Actor> Actors(PPCContext& ctx, uint8_t* base);
    std::vector<std::pair<uint32_t, uint64_t>> Names();  // every actor and its name in the session
    uint32_t PlayerActor(uint32_t slot);  // that player's actor here (0 if none)
    uint32_t Slot();                      // this machine's
    std::vector<uint32_t> Stats(PPCContext& ctx, uint8_t* base);  // EStatInt values of the current game
    // A hit by this machine's player, as one of its attacks would land it; amount <= 0: what it has left.
    bool Damage(PPCContext& ctx, uint8_t* base, uint32_t actor, float amount);
    bool Stun(PPCContext& ctx, uint8_t* base, uint32_t actor);  // a titan's stamina to 0
    bool Teleport(PPCContext& ctx, uint8_t* base, float x, float y, float z);  // this machine's player
    bool StickTo(float x, float z, float& lx, float& ly);  // the stick that walks that way in the world, on this camera
    bool Stunned(uint32_t actor);  // a titan that can be jacked
    bool OnFoot(uint32_t slot);
    bool Out(uint32_t slot);         // that player is knocked out (its character waits aside)
    uint64_t Riding(uint32_t slot);  // the name of the titan that player rides (0: none)
}

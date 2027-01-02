#pragma once
// Online: the characters another machine moves (docs/internals/multiplayer.md, "Characters driven by another
// machine"). Their poses come as timed samples; this machine shows them a little in the past, between two samples,
// and puts them there through the game's own move message, so the picture, the physics body, the room and what the
// character wears all agree. Everything here runs on the game thread.

#include <cstdint>

struct PPCContext;

namespace mp::follow
{
    bool Enabled();  // CRASH_MP_FOLLOW=0 (tests): the pictures moved over the local simulation, as before

    struct Node  // where a character is in its fight tree (mp_actions.h)
    {
        uint32_t sequence = 0, node = 0, exit = 0, tree1 = 0, tree2 = 0;
    };
    struct Pose
    {
        float axes[9]{}, pos[3]{};
        Node node;
    };

    void Reset();  // a new level
    // A pose of `key` (an actor's name, or RiderKey) from machine `slot`, at that machine's clock `sentMs`.
    void Add(uint64_t key, uint32_t slot, uint32_t sentMs, const Pose& pose);
    // The pose to show now. `here` is where the character is on this machine (blended from when it starts to
    // follow). False: nothing recent.
    bool Get(uint64_t key, uint32_t slot, const float here[3], Pose& out);
    void Drop(uint64_t key);     // its samples are from another time (a player on foot that now rides)
    void Release(uint64_t key);  // this machine moves it for now: the next Get blends from where it left it
    constexpr uint64_t RiderKey(uint32_t slot) { return 0xFFFFFFFF00000000ull | slot; }  // the titan that slot rides

    constexpr uint64_t WalkerKey(uint32_t slot) { return 0xFFFFFFFE00000000ull | slot; }  // that slot's player, on foot

    // The actors to put somewhere in this frame's physics step.
    void ClearTargets();
    void SetTarget(uint32_t actor, uint32_t physics, const Pose& pose);
    void Forget(uint32_t actor);  // it is being deleted
    void Finish(PPCContext& ctx, uint8_t* base);  // after the physics step: those it did not move
    // Since the last call: moved by the game's step, moved by Finish.
    void Counts(uint64_t& stepped, uint64_t& finished);
}

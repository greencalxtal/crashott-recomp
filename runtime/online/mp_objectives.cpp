#include "mp_objectives.h"
#include "mp.h"
#include "../diagnostics.h"
#include "../kernel/memory.h"
#include <ppc_config.h>
#include "../cpu/ppc_registers.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <unordered_map>
#include <vector>

extern "C" PPC_FUNC(__imp__sub_822009A0);  // CObjective's update (r3 = objective, f1 = dt)

// CObjective: +8 u64 hash of its script name (the same on every machine), +24 begin and +28 end of the array of
// step pointers, +40 the current step, +44 flags (0x20 set while the update runs; a restart clears it).
// A step's vtable: slot 1 = done? (1), slot 2 = execute. Requirements check in slot 1 and do nothing in slot 2;
// actions act in slot 2 (some prepare in slot 1 and say when they can).
PPC_EXTERN_FUNC(sub_8213B2B8);  // the trigger volume of a name
PPC_EXTERN_FUNC(sub_8211C400);  // the interaction of a name
// How an action finds its actor: the managers, the manager of a number, the actor of a name's hash.
PPC_EXTERN_FUNC(sub_821FB4F0);
PPC_EXTERN_FUNC(sub_821FA440);
PPC_EXTERN_FUNC(sub_8224E5E0);

namespace
{
    constexpr uint32_t NAME = 8, BEGIN = 24, END = 28, CURRENT = 40, FLAGS = 44;
    constexpr uint8_t RUNNING = 0x20;
    // Slot 1 of every requirement and boolean requirement class (private/symbols/rtti.json) is in this range.
    constexpr uint32_t REQUIREMENT_FIRST = 0x82216000, REQUIREMENT_END = 0x8221B000;
    constexpr uint64_t NO_HOST_MS = 20000;   // no BEGIN this long after a level load: play locally
    constexpr uint32_t ACTION_WAIT = 600;    // updates an action may take to be ready before it is forced
    constexpr size_t STEPS_PER_MESSAGE = 90, STEP_BYTES = 10;

    struct Step
    {
        uint64_t name;
        uint16_t index;
    };

    // Host: every step executed since the level was loaded, and how far each client has been sent it.
    std::vector<Step> g_log;
    bool g_ready[mp::MAX_PLAYERS]{};
    size_t g_sent[mp::MAX_PLAYERS]{};
    uint32_t g_epoch = 1;
    uint32_t g_beginLevel = 0;  // client: the level of the host's log being received

    uint32_t LevelNumber() { return LoadBE32(0x824A7A24 + 24) + 1; }  // the level up (managers +24); 0 = not set yet

    // The host's log is of another level: its steps would run the objectives of the same name here (a crash). Asked
    // when they are run, not when they arrive: a level that is loading has not said its number yet.
    bool OtherLevel() { return g_beginLevel && LevelNumber() && g_beginLevel != LevelNumber(); }

    void SendBegin(uint32_t slot)
    {
        uint32_t data[2] = { g_epoch, LevelNumber() };
        mp::net::SendEvent(slot, mp::objectives::EVENT_BEGIN, data, sizeof(data));
    }

    // Client: the host's steps not run here yet, per objective.
    std::unordered_map<uint64_t, std::deque<uint16_t>> g_queue;
    bool g_following = false;  // the host's log of this level has begun
    bool g_local = false;      // no host: this level's objectives run on their own
    bool g_needReady = false;
    uint64_t g_loadedAt = 0;
    bool g_sawLevel = false;  // a level was up since the last reset
    std::unordered_map<uint32_t, uint32_t> g_polledDone;  // objective -> requirement that already said 1
    std::unordered_map<uint32_t, uint32_t> g_actionWait;

    // Where each objective running here is, by name (checkpoints, ForceNext).
    struct Seen
    {
        uint32_t index = 0, count = 0, check = 0, forced = 0, ran = 0, ptr = 0, order = 0;
        uint64_t updatedAt = 0, blockedAt = 0;
    };
    std::unordered_map<uint64_t, Seen> g_seen;
    // How often NextWait has handed out each step. Kept across restarts: a looping objective (it arms itself again
    // once done) would otherwise win over the rest of the level for ever.
    std::map<std::pair<uint64_t, uint32_t>, uint32_t> g_handed;
    uint64_t g_stepsRun = 0, g_force = 0;
    uint32_t g_order = 0;  // objectives seen
    bool g_replaying = false;

    // Slot 1 of the requirements a level's story waits on (private/symbols/rtti.json): boolean or / and / not,
    // fade, hidden idol, interaction, jack, jacking, actors in group, enemies alive, cinematic, sequencer,
    // state prop, trigger volume. Not the ones a level watches all along (flags, game over, deaths, timers).
    bool IsStoryWait(uint32_t check)
    {
        switch (check)
        {
        case 0x82216C50: case 0x82216FB0: case 0x82217128: case 0x82217480: case 0x822175E0: case 0x82217BD8:
        case 0x82217D00: case 0x822182C8: case 0x822184B0: case 0x82218788: case 0x82219908: case 0x82219E98:
        case 0x8221A020: case 0x8221A108:
            return true;
        }
        return false;
    }

    bool Probe()
    {
        static const bool on = [] {
            const char* e = getenv("CRASH_MP_OBJECTIVE_PROBE");
            return e && !strcmp(e, "1");
        }();
        return on;
    }

    bool SyncOn()
    {
        static const bool off = [] {
            const char* e = getenv("CRASH_MP_OBJECTIVE_SYNC");
            return e && !strcmp(e, "0");
        }();
        return !off && mp::Enabled() && mp::net::GameRole() != mp::net::Role::None;
    }

    uint32_t Load(uint8_t* base, uint32_t address) { return PPC_LOAD_U32(address); }

    bool GuestPointer(uint32_t p) { return (p >= 0x40000000 && p < 0x7F000000) || (p >= 0xA0000000 && p < 0xC0000000); }

    // CRASH_MP_OBJECTIVE_PROBE=1: every step executed (tools/objective_compare.py compares the two logs).
    void CountRun(uint64_t name, uint32_t index)
    {
        g_stepsRun++;
        g_seen[name].ran = index + 1;
    }

    void ProbeRun(uint64_t name, uint32_t index)
    {
        if (Probe())
            Log("[mp][objective] run id=%016llX step=%u", (unsigned long long)name, index);
    }

    void LogRun(uint64_t name, uint32_t index)
    {
        CountRun(name, index);
        ProbeRun(name, index);
    }

    // Slot `slot` of the step's vtable.
    uint32_t Method(uint8_t* base, uint32_t step, uint32_t slot) { return Load(base, Load(base, step) + slot * 4); }

    // Calls a step's method as the game's update does: r3 = step, r4 = objective, f1 = dt, below the frame the
    // original would have made.
    uint32_t CallStep(const PPCContext& ctx, uint8_t* base, uint32_t step, uint32_t slot, uint32_t objective, double dt)
    {
        PPCContext call = ctx;
        call.r1.u32 = ctx.r1.u32 - 112;
        PPC_STORE_U32(call.r1.u32, ctx.r1.u32);
        call.r3.u64 = step;
        call.r4.u64 = objective;
        call.f1.f64 = dt;
        uint32_t target = Method(base, step, slot);
        (PPC_LOOKUP_FUNC(base, target))(call, base);
        return call.r3.u32;
    }

    bool IsRequirement(uint8_t* base, uint32_t step)
    {
        uint32_t check = Method(base, step, 1);
        return check >= REQUIREMENT_FIRST && check < REQUIREMENT_END;
    }

    // CActionResetPlayer: its vtable's slot 1 is vf01 (0x8220DB10), whose first run is sub_8220D830 (the knock-out).
    constexpr uint32_t RESET_VF01 = 0x8220DB10, RESET_RUN = 0x8220D830;
    bool IsResetStep(uint8_t* base, uint32_t step)
    {
        for (uint32_t slot : { 1u, 2u })
        {
            uint32_t target = Method(base, step, slot);
            if (target == RESET_VF01 || target == RESET_RUN)
                return true;
        }
        return false;
    }

    // Host: the player's reset (CActionResetPlayer) that was recorded for this objective, and that player's knock-out
    // is still on. The reset runs every frame while the player is down; the first round is the one that is recorded.
    std::unordered_map<uint64_t, uint32_t> g_resetRecorded;  // objective -> the player index + 1 of its recorded reset

    // The game's own loop (sub_822009A0), recording each step it executes. The steps of one call (one round, from
    // its first step to the restart or the wait that blocks) are recorded together when the call ends. A round that
    // resets a player whose knock-out is still on is not recorded (the first one was): a death is one knock-out on
    // the client, however many frames the host spent in it. The reset still runs here, as the game runs it.
    void HostUpdate(PPCContext& ctx, uint8_t* base)
    {
        uint32_t objective = ctx.r3.u32;
        double dt = ctx.f1.f64;
        uint64_t name = PPC_LOAD_U64(objective + NAME);
        PPC_STORE_U8(objective + FLAGS, PPC_LOAD_U8(objective + FLAGS) | RUNNING);
        uint32_t current = Load(base, objective + CURRENT);
        std::vector<Step> round;
        bool roundActs = false, repeat = false;
        // The probe's lines are the recorded steps only: a repeated round (a knock-out that is still on) runs here
        // every frame but is not the client's to run.
        auto record = [&] {
            for (const Step& s : round)
                ProbeRun(s.name, s.index);
            g_log.insert(g_log.end(), round.begin(), round.end());
        };
        while (current != Load(base, objective + END))
        {
            uint32_t step = Load(base, current);
            if (!repeat && IsResetStep(base, step))
            {
                uint32_t player = Load(base, step + 4);  // the action's player index (as sub_8220D830 reads it)
                auto recorded = g_resetRecorded.find(name);
                if (recorded != g_resetRecorded.end() && recorded->second == player + 1 && mp::objectives::ResetHeld(player))
                {
                    repeat = true;
                    if (!roundActs)
                        round.clear();  // only waits so far: the whole round is a repeat
                    if (Probe())
                        Log("[mp][objective] host: reset of player %u repeated while knocked out, round not recorded", player + 1);
                }
                else if (!repeat)
                    g_resetRecorded[name] = player + 1;
            }
            if (CallStep(ctx, base, step, 1, objective, dt) != 1)
            {
                if (g_force != name)
                {
                    PPC_STORE_U32(objective + CURRENT, current);
                    record();
                    return;
                }
                g_force = 0;  // a test satisfies this wait
            }
            uint32_t index = (current - Load(base, objective + BEGIN)) / 4;
            CallStep(ctx, base, step, 2, objective, dt);
            if (!repeat)
            {
                round.push_back({ name, uint16_t(index) });
                if (!IsRequirement(base, step))
                    roundActs = true;
            }
            CountRun(name, index);
            if (!(PPC_LOAD_U8(objective + FLAGS) & RUNNING))
            {
                record();
                return;  // restarted: the restart set the current step
            }
            current += 4;
        }
        PPC_STORE_U32(objective + CURRENT, Load(base, objective + END));
        record();
    }

    // CActionStatePropMessage (+4 the prop's name) says nothing to a prop that is not up yet, and never again. The host
    // ran it when it was; a client that catches up with the host's steps while its level loads waits for it.
    bool PropNotUp(const PPCContext& ctx, uint8_t* base, uint32_t step)
    {
        static const bool off = [] {
            const char* e = getenv("CRASH_MP_PROP_WAIT");
            return e && !strcmp(e, "0");
        }();
        if (off || Method(base, step, 2) != 0x82211C18)
            return false;
        PPCContext call = ctx;
        call.r1.u32 = ctx.r1.u32 - 112;
        PPC_STORE_U32(call.r1.u32, ctx.r1.u32);
        sub_821FB4F0(call, base);
        call.r4.u64 = 17;
        sub_821FA440(call, base);
        call.r4.u64 = step + 4;
        sub_8224E5E0(call, base);
        uint32_t actor = call.r3.u32;
        return !actor || !(PPC_LOAD_U8(actor + 52) & 0x80);
    }

    // Client: runs the steps the host ran; otherwise the current requirement is only looked at (its check starts
    // what the player sees: a fade, a cinematic, a prompt) and never advances the objective.
    void ClientUpdate(PPCContext& ctx, uint8_t* base)
    {
        uint32_t objective = ctx.r3.u32;
        double dt = ctx.f1.f64;
        uint64_t name = PPC_LOAD_U64(objective + NAME);
        PPC_STORE_U8(objective + FLAGS, PPC_LOAD_U8(objective + FLAGS) | RUNNING);
        auto queued = g_queue.find(name);
        while (queued != g_queue.end() && !queued->second.empty())
        {
            uint32_t begin = Load(base, objective + BEGIN), count = (Load(base, objective + END) - begin) / 4;
            uint16_t index = queued->second.front();
            if (index >= count)
            {
                Log("[mp][objective] client: step %u of %016llX does not exist here (%u steps)", index,
                    (unsigned long long)name, count);
                queued->second.pop_front();
                continue;
            }
            uint32_t current = begin + index * 4, step = Load(base, current);
            PPC_STORE_U32(objective + CURRENT, current);  // the host may have gone back, or skipped ahead
            auto polled = g_polledDone.find(objective);
            bool done = polled != g_polledDone.end() && polled->second == step;
            if (!done && CallStep(ctx, base, step, 1, objective, dt) != 1 && !IsRequirement(base, step) &&
                ++g_actionWait[objective] < ACTION_WAIT)
                return;  // an action still getting ready (a template loading)
            if (PropNotUp(ctx, base, step) && ++g_actionWait[objective] < ACTION_WAIT)
                return;
            g_actionWait.erase(objective);
            g_polledDone.erase(objective);
            CallStep(ctx, base, step, 2, objective, dt);
            LogRun(name, index);
            queued->second.pop_front();
            if (!(PPC_LOAD_U8(objective + FLAGS) & RUNNING))
                return;
            PPC_STORE_U32(objective + CURRENT, current + 4);
        }
        uint32_t current = Load(base, objective + CURRENT);
        if (current == Load(base, objective + END))
            return;
        uint32_t step = Load(base, current);
        auto polled = g_polledDone.find(objective);
        if (!IsRequirement(base, step) || (polled != g_polledDone.end() && polled->second == step))
            return;
        if (CallStep(ctx, base, step, 1, objective, dt) == 1)
            g_polledDone[objective] = step;
    }

    void Note(uint8_t* base, uint32_t objective)
    {
        uint32_t begin = Load(base, objective + BEGIN), end = Load(base, objective + END);
        uint32_t current = Load(base, objective + CURRENT);
        if (end < begin || current < begin || current > end || end - begin > 0x4000)
            return;
        Seen& seen = g_seen[PPC_LOAD_U64(objective + NAME)];
        if (!seen.order)
            seen.order = ++g_order;
        uint32_t index = (current - begin) / 4, check = current == end ? 0 : Method(base, Load(base, current), 1);
        if (seen.index != index || seen.check != check)
            seen.blockedAt = mp::NowMs(), seen.forced = 0;
        seen.ptr = current == end ? 0 : Load(base, current);
        seen.index = index;
        seen.count = (end - begin) / 4;
        seen.check = check;
        seen.updatedAt = mp::NowMs();
    }

    void ProbeAfter(uint8_t* base, uint32_t objective)
    {
        static std::unordered_map<uint32_t, uint64_t> seen;
        uint32_t begin = Load(base, objective + BEGIN), end = Load(base, objective + END);
        uint32_t current = Load(base, objective + CURRENT);
        if (end < begin || current < begin || current > end || end - begin > 0x4000)
            return;
        uint32_t index = (current - begin) / 4, count = (end - begin) / 4;
        uint64_t state = uint64_t(index) << 32 | count;
        auto [it, added] = seen.emplace(objective, state);
        if (!added && it->second == state)
            return;
        it->second = state;
        Log("[mp][objective] id=%016llX obj=%08X step=%u/%u t=%llu", (unsigned long long)PPC_LOAD_U64(objective + NAME),
            objective, index, count, (unsigned long long)mp::NowMs());
    }
}

namespace mp::objectives
{
    void SessionChanged()
    {
        g_queue.clear();
        g_following = false;
        g_local = false;
        g_needReady = g_loadedAt != 0;
        memset(g_ready, 0, sizeof(g_ready));
        memset(g_sent, 0, sizeof(g_sent));
    }

    void PlayerLeft(uint32_t slot)
    {
        if (slot < mp::MAX_PLAYERS)
            g_ready[slot] = false, g_sent[slot] = 0;
    }

    void LevelLoaded()
    {
        if (!SyncOn())
        {
            // Offline: nothing to follow later (a session opened in this level plays it locally).
            g_loadedAt = 0;
            return;
        }
        // A level loads in several of these calls; steps already run in between are part of the same level.
        if (g_loadedAt && !g_sawLevel)
            return;
        g_sawLevel = false;
        g_log.clear();
        g_epoch++;
        g_seen.clear();
        g_force = 0;
        g_queue.clear();
        g_polledDone.clear();
        g_actionWait.clear();
        g_resetRecorded.clear();
        g_following = false;
        g_local = false;
        g_needReady = true;
        g_loadedAt = mp::NowMs();
        memset(g_sent, 0, sizeof(g_sent));
        if (mp::net::GameRole() == mp::net::Role::Host)
            for (uint32_t slot = 1; slot < mp::MAX_PLAYERS; ++slot)
                if (g_ready[slot])
                    SendBegin(slot);
    }

    void OnEvent(uint32_t fromSlot, uint8_t type, const uint8_t* data, size_t size)
    {
        auto role = mp::net::GameRole();
        if (role == mp::net::Role::Host && type == EVENT_READY && fromSlot > 0 && fromSlot < mp::MAX_PLAYERS)
        {
            g_ready[fromSlot] = true;
            g_sent[fromSlot] = 0;
            SendBegin(fromSlot);
            Log("[mp][objective] host: player %u is ready, %zu steps to send", fromSlot + 1, g_log.size());
        }
        else if (role == mp::net::Role::Client && fromSlot == 0 && type == EVENT_BEGIN)
        {
            // The steps that follow are of the host's level: of no use in another (objectives of the same name there
            // would run them: a crash). Loading that level asks for them again.
            uint32_t theirs[2]{};
            if (size >= sizeof(theirs))
                memcpy(theirs, data, sizeof(theirs));
            g_beginLevel = theirs[1];
            g_queue.clear();
            g_following = true;
            g_local = false;
            Log("[mp][objective] client: following the host's objectives");
        }
        else if (role == mp::net::Role::Client && fromSlot == 0 && type == EVENT_STEPS)
        {
            for (size_t at = 0; at + STEP_BYTES <= size; at += STEP_BYTES)
            {
                uint64_t name = 0;
                for (int i = 0; i < 8; ++i)
                    name = name << 8 | data[at + i];
                g_queue[name].push_back(uint16_t(data[at + 8] << 8 | data[at + 9]));
            }
        }
    }

    bool Following() { return g_replaying; }

    uint64_t StepsRun() { return g_stepsRun; }

    // CRequirementTriggerVolume: +8 its volume behaviour, +28 of it the actor, +44 of that the transform.
    bool VolumeCentre(PPCContext& ctx, uint8_t* base, uint32_t step, float out[3])
    {
        uint32_t volume = step ? Load(base, step + 8) : 0;
        if (step && !volume)
        {
            PPCContext call = ctx;
            call.r3.u64 = step + 12;  // its name's hash
            sub_8213B2B8(call, base);
            volume = call.r3.u32;
        }
        uint32_t owner = volume ? Load(base, volume + 28) : 0;
        uint32_t xform = owner ? Load(base, owner + 44) : 0;
        if (!xform)
            return false;
        for (int i = 0; i < 3; ++i)
        {
            uint32_t bits = Load(base, xform + 48 + i * 4);
            memcpy(&out[i], &bits, 4);
        }
        return true;
    }

    // The trigger volume a step waits for, also inside an "and" (its two halves at +4 and +8): "players here and the
    // Spike scene over" is reached by going there too.
    uint32_t VolumeStep(uint8_t* base, uint32_t step, int depth = 0)
    {
        if (!step || depth > 4)
            return 0;
        uint32_t check = Method(base, step, 1);
        if (check == 0x82219908)
            return step;
        if (check != 0x82219E98)
            return 0;
        uint32_t found = VolumeStep(base, Load(base, step + 4), depth + 1);
        return found ? found : VolumeStep(base, Load(base, step + 8), depth + 1);
    }

    // CRequirementInteraction: +4 the name of what is used; its node's first word is the behaviour, placed like a
    // volume's.
    constexpr float USE_REACH = 80;
    constexpr float SIDE_AREA = 350;  // autoplay goes to use only what is this near

    bool InteractionCentre(PPCContext& ctx, uint8_t* base, uint32_t step, float out[3])
    {
        if (!step)
            return false;
        PPCContext call = ctx;
        call.r3.u64 = step + 4;
        sub_8211C400(call, base);
        uint32_t node = call.r3.u32;  // in the engine's list of things to use: its first word is the actor
        uint32_t actor = GuestPointer(node) ? Load(base, node) : 0;
        uint32_t xform = GuestPointer(actor) ? Load(base, actor + 44) : 0;
        if (!GuestPointer(xform))
            return false;
        for (int i = 0; i < 3; ++i)
        {
            uint32_t bits = Load(base, xform + 48 + i * 4);
            memcpy(&out[i], &bits, 4);
        }
        return true;
    }

    bool NextWait(PPCContext& ctx, uint8_t* base, const float* from, StoryWait& wait)
    {
        if (mp::net::GameRole() != mp::net::Role::Host)
            return false;
        uint64_t now = mp::NowMs(), best = 0;
        double bestScore = 0;
        uint32_t ptr = 0;
        for (const auto& [name, seen] : g_seen)
        {
            if (now - seen.updatedAt >= 1000 || !IsStoryWait(seen.check) || seen.forced >= 3)
                continue;
            uint32_t volume = VolumeStep(base, seen.ptr);
            uint32_t waits = volume ? 0x82219908 : seen.check;
            int rank;
            switch (waits)
            {
            case 0x82217BD8: case 0x82217D00: rank = 0; break;          // group, enemies alive
            case 0x82217480: case 0x822175E0: rank = 1; break;          // jack, jacking
            case 0x82219908: rank = 2; break;                           // trigger volume
            case 0x82217128: rank = 3; break;                           // interaction
            case 0x82219E98: case 0x8221A020: case 0x8221A108: rank = 5; break;  // and / or / not: often watchers
            default: rank = 4; break;
            }
            // A level arms all its volumes at once, so of those the nearest is the next one on the way: the first
            // registered can be at the far end of the level.
            double within = seen.order;
            if (waits == 0x82219908 || waits == 0x82217128)
            {
                float at[3];
                within = 1e5 + seen.order;
                bool placed = volume ? VolumeCentre(ctx, base, volume, at)
                                                       : InteractionCentre(ctx, base, seen.ptr, at);
                if (from && placed)
                {
                    float away = std::hypot(at[0] - from[0], at[1] - from[1], at[2] - from[2]);
                    // Something to use counts only close by, as a volume close by (the mojo room's way out): far
                    // off it is some other part of the level.
                    // A volume that far is a side area (a mojo room, from anywhere in its level): going there
                    // leaves the story behind.
                    if (volume && away > SIDE_AREA)
                        continue;
                    if (volume)
                        within = away;
                    else if (away < USE_REACH)
                        rank = 2, within = away;
                }
            }
            auto handed = g_handed.find({ name, seen.index });
            double score = (handed == g_handed.end() ? 0 : handed->second) * 1e9 + rank * 1e6 + within;
            if (!best || score < bestScore)
            {
                best = name, bestScore = score, ptr = volume ? volume : seen.ptr;
                wait = StoryWait{ name, seen.index, waits, seen.forced };
            }
        }
        if (wait.check == 0x82219908)
            wait.hasPosition = VolumeCentre(ctx, base, ptr, wait.pos);
        else if (wait.check == 0x82217128)
            wait.hasPosition = InteractionCentre(ctx, base, ptr, wait.pos) && from &&
                               std::hypot(wait.pos[0] - from[0], wait.pos[1] - from[1], wait.pos[2] - from[2]) < USE_REACH;
        g_seen[best].forced++;
        g_handed[{ best, wait.step }]++;
        return true;
    }

    void Force(uint64_t objective)
    {
        Log("[mp][test] forced id=%016llX", (unsigned long long)objective);
        g_force = objective;
    }

    void Dump(const char* checkpoint)
    {
        uint64_t now = mp::NowMs();
        for (const auto& [name, seen] : g_seen)
            if (now - seen.updatedAt < 1000)
                Log("[mp][test] cp %s objective id=%016llX step=%u/%u", checkpoint, (unsigned long long)name, seen.ran,
                    seen.count);
    }

    int StepsOf(uint64_t objective)
    {
        auto it = g_seen.find(objective);
        return it != g_seen.end() && mp::NowMs() - it->second.updatedAt < 1000 ? int(it->second.ran) : -1;
    }

    void Tick()
    {
        if (!SyncOn())
            return;
        g_sawLevel = g_sawLevel || mp::InLevel();
        auto role = mp::net::GameRole();
        if (role == mp::net::Role::Client)
        {
            if (g_needReady)
            {
                g_needReady = false;
                mp::net::SendEvent(0, EVENT_READY, nullptr, 0);
            }
            return;
        }
        uint8_t message[STEPS_PER_MESSAGE * STEP_BYTES];
        for (uint32_t slot = 1; slot < mp::MAX_PLAYERS; ++slot)
            while (g_ready[slot] && g_sent[slot] < g_log.size())
            {
                size_t count = std::min(STEPS_PER_MESSAGE, g_log.size() - g_sent[slot]);
                for (size_t i = 0; i < count; ++i)
                {
                    const Step& step = g_log[g_sent[slot] + i];
                    uint8_t* out = message + i * STEP_BYTES;
                    for (int b = 0; b < 8; ++b)
                        out[b] = uint8_t(step.name >> (56 - b * 8));
                    out[8] = uint8_t(step.index >> 8);
                    out[9] = uint8_t(step.index);
                }
                mp::net::SendEvent(slot, EVENT_STEPS, message, count * STEP_BYTES);
                g_sent[slot] += count;
            }
    }
}

PPC_FUNC(sub_822009A0)
{
    uint32_t objective = ctx.r3.u32;
    bool sync = SyncOn();
    // A client with no level load of this session (it was in the level already) or no word from the host plays
    // this level on its own.
    if (sync && mp::net::GameRole() == mp::net::Role::Client && !g_following && !g_local &&
        (!g_loadedAt || mp::NowMs() - g_loadedAt > NO_HOST_MS))
    {
        g_local = true;
        Log("[mp][objective] client: nothing from the host for this level, the objectives run on their own");
    }
    if (!sync || g_local || (mp::net::GameRole() == mp::net::Role::Client && OtherLevel()))
        __imp__sub_822009A0(ctx, base);
    else if (mp::net::GameRole() == mp::net::Role::Host)
        HostUpdate(ctx, base);
    else
    {
        g_replaying = true;
        ClientUpdate(ctx, base);
        g_replaying = false;
    }
    if (sync)
        Note(base, objective);
    if (Probe())
        ProbeAfter(base, objective);
}

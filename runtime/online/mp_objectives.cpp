#include "mp_objectives.h"
#include "mp.h"
#include "../diagnostics.h"
#include "../kernel/memory.h"
#include <ppc_config.h>
#include "../cpu/ppc_registers.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <unordered_map>
#include <vector>

extern "C" PPC_FUNC(__imp__sub_822009A0);  // CObjective's update (r3 = objective, f1 = dt)

// CObjective: +8 u64 hash of its script name (the same on every machine), +24 begin and +28 end of the array of
// step pointers, +40 the current step, +44 flags (0x20 set while the update runs; a restart clears it).
// A step's vtable: slot 1 = done? (1), slot 2 = execute. Requirements check in slot 1 and do nothing in slot 2;
// actions act in slot 2 (some prepare in slot 1 and say when they can).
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

    // Client: the host's steps not run here yet, per objective.
    std::unordered_map<uint64_t, std::deque<uint16_t>> g_queue;
    bool g_following = false;  // the host's log of this level has begun
    bool g_local = false;      // no host: this level's objectives run on their own
    bool g_needReady = false;
    uint64_t g_loadedAt = 0;
    bool g_sawLevel = false;  // a level was up since the last reset
    std::unordered_map<uint32_t, uint32_t> g_polledDone;  // objective -> requirement that already said 1
    std::unordered_map<uint32_t, uint32_t> g_actionWait;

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

    // CRASH_MP_OBJECTIVE_PROBE=1: every step executed (tools/objective_compare.py compares the two logs).
    void LogRun(uint64_t name, uint32_t index)
    {
        if (Probe())
            Log("[mp][objective] run id=%016llX step=%u", (unsigned long long)name, index);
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

    // The game's own loop (sub_822009A0), recording each step it executes.
    void HostUpdate(PPCContext& ctx, uint8_t* base)
    {
        uint32_t objective = ctx.r3.u32;
        double dt = ctx.f1.f64;
        uint64_t name = PPC_LOAD_U64(objective + NAME);
        PPC_STORE_U8(objective + FLAGS, PPC_LOAD_U8(objective + FLAGS) | RUNNING);
        uint32_t current = Load(base, objective + CURRENT);
        while (current != Load(base, objective + END))
        {
            uint32_t step = Load(base, current);
            if (CallStep(ctx, base, step, 1, objective, dt) != 1)
            {
                PPC_STORE_U32(objective + CURRENT, current);
                return;
            }
            uint32_t index = (current - Load(base, objective + BEGIN)) / 4;
            CallStep(ctx, base, step, 2, objective, dt);
            g_log.push_back({ name, uint16_t(index) });
            LogRun(name, index);
            if (!(PPC_LOAD_U8(objective + FLAGS) & RUNNING))
                return;  // restarted: the restart set the current step
            current += 4;
        }
        PPC_STORE_U32(objective + CURRENT, Load(base, objective + END));
    }

    bool IsRequirement(uint8_t* base, uint32_t step)
    {
        uint32_t check = Method(base, step, 1);
        return check >= REQUIREMENT_FIRST && check < REQUIREMENT_END;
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
        g_queue.clear();
        g_polledDone.clear();
        g_actionWait.clear();
        g_following = false;
        g_local = false;
        g_needReady = true;
        g_loadedAt = mp::NowMs();
        memset(g_sent, 0, sizeof(g_sent));
        if (mp::net::GameRole() == mp::net::Role::Host)
            for (uint32_t slot = 1; slot < mp::MAX_PLAYERS; ++slot)
                if (g_ready[slot])
                    mp::net::SendEvent(slot, EVENT_BEGIN, &g_epoch, sizeof(g_epoch));
    }

    void OnEvent(uint32_t fromSlot, uint8_t type, const uint8_t* data, size_t size)
    {
        auto role = mp::net::GameRole();
        if (role == mp::net::Role::Host && type == EVENT_READY && fromSlot > 0 && fromSlot < mp::MAX_PLAYERS)
        {
            g_ready[fromSlot] = true;
            g_sent[fromSlot] = 0;
            mp::net::SendEvent(fromSlot, EVENT_BEGIN, &g_epoch, sizeof(g_epoch));
            Log("[mp][objective] host: player %u is ready, %zu steps to send", fromSlot + 1, g_log.size());
        }
        else if (role == mp::net::Role::Client && fromSlot == 0 && type == EVENT_BEGIN)
        {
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
    if (!sync || g_local)
        __imp__sub_822009A0(ctx, base);
    else if (mp::net::GameRole() == mp::net::Role::Host)
        HostUpdate(ctx, base);
    else
        ClientUpdate(ctx, base);
    if (Probe())
        ProbeAfter(base, objective);
}

#include "mp_sim.h"

#include "mp.h"
#include "mp_lockstep.h"
#include "../dev/dev_tools.h"
#include "../audio/audio_clock.h"
#include "../diagnostics.h"
#include "../diagnostics_host.h"
#include "../settings/direct_boot.h"
#include "../kernel/input.h"
#include "../kernel/kernel.h"
#include "../kernel/memory.h"
#include "../kernel/objects.h"
#include "../kernel/xinput_types.h"

#include <ppc_config.h>
#include "../cpu/ppc_registers.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

extern "C" PPC_FUNC(__imp__sub_82225AD0);  // CRenderManager::vf10: draws the level with the camera at +356
extern "C" PPC_FUNC(__imp__sub_82254AC0);  // frustum visibility test (returns 0 = culled)
extern "C" PPC_FUNC(__imp__sub_82256EC0);  // drawable cull/draw pass: sets bit6 of drawable+336 by camera frustum
extern "C" PPC_FUNC(__imp__sub_821FC198);  // CUberManager::vf10: the main loop; f1 = the frame's time
extern "C" PPC_FUNC(__imp__sub_823D33C0);  // rand()
extern "C" PPC_FUNC(__imp__sub_823E8988);  // QueryPerformanceCounter(u64* out)

PPC_EXTERN_FUNC(sub_822F2060);  // pure3d::VectorCamera::vf26
namespace
{
    constexpr double STEP = 1.0 / 60.0;
    constexpr uint64_t STEP_US = 16667;
    constexpr uint32_t COUNTER_FREQUENCY = 0x824B4688;
    constexpr uint32_t GAME_TIME = 0x8249D640;  // float: seconds of game time since the start (props turn by it)
    constexpr uint32_t FIXED_GAME_TIME = 0x44800000;  // 1024.0f
    constexpr uint32_t COLLISION_TURN = 0x824A2538;  // counts updates: which collision groups this one tests
    constexpr uint32_t UPDATE_COUNT = 320;           // the main loop's own count of updates
    constexpr int START_AFTER = 600;
    constexpr uint32_t MANAGER_CAMERA = 356, CAMERA_POSITION = 216, CAMERA_DIRECTION = 228, CAMERA_SIZE = 256;
    constexpr float VIEW_DISTANCE = 8.0f, VIEW_HEIGHT = 1.5f;  // behind the own player, a little above
    constexpr uint32_t STEP_TIME = 144;  // the main loop's own sum of dt
    // The states of the game's inline multiply-with-carry generators (two words each).
    constexpr uint32_t RANDOM_STATES[] = {
        0x82482EE0, 0x82482FBC, 0x82494FF4, 0x8249504C, 0x824973EC, 0x824973F8, 0x824974EC, 0x82497538,
        0x824993A8, 0x82499648, 0x82499670, 0x8249D2F0, 0x8249D378, 0x8249D8B4, 0x8249D934, 0x824A7020,
        0x824A7560, 0x824A7C5C, 0x824A7F64, 0x824A83E0, 0x824A8D2C, 0x824FC4F0, 0x82524560, 0x8252456C,
        0x825256FC, 0x82525708, 0x8252571C, 0x82525724, 0x82526320,
    };

    constexpr uint32_t UPDATE_THRESHOLD = 0x8201EF70;  // the main loop updates once its sum of dt reaches it
    constexpr float HELD_STEP = 1e-7f;                 // time while the level loads: as good as none
    constexpr int SETTLED = 180;                       // updates with no actor appearing or leaving
    // Far beyond the host's uptime, so the game's clock never runs backwards.
    constexpr uint64_t CLOCK_BASE_US = 4000000000000ull;

    int g_step = -1;        // -1 until the level is whole
    bool g_held = false;    // the level is loading: its time stands still
    int g_settled = 0;
    size_t g_actors = 0;
    int g_heldUpdates = 0;
    uint64_t g_updates = 0;  // all of them, menus and held ones included
    uint32_t g_rand = 0;
    FILE* g_out = nullptr;
    std::map<uint64_t, std::string> g_last;  // actor name -> its last line (only changes are written)
    thread_local bool t_step = false;        // inside a simulation step
    thread_local bool t_followDraw = false;   // inside a per-player follow-view draw

    std::mutex g_padMutex;
    XINPUT_GAMEPAD g_pads[2]{};
    bool g_padsSet = false;
    XINPUT_GAMEPAD g_localPad{};  // under g_padMutex

    // Walk, jump, attack and the jack button, a function of the step alone.
    XINPUT_GAMEPAD ScriptedPad(int step, uint32_t user)
    {
        XINPUT_GAMEPAD pad{};
        // tools/dev_lua/sim_fight.lua puts a Spike in front of each player at 19 s and 62 s: stun it (X), jack
        // it (B), ride and attack, leave it (B) and fight on foot.
        for (int start : {19 * 60, 62 * 60})
        {
            // every 100 s, as sim_fight.lua
            int f = step % 6000 - start - int(user) * 17;
            if (f < 0 || f >= 26 * 60)
                continue;
            if ((f >= 60 && f < 240 && f % 30 < 6) || (f >= 540 && f % 40 < 6))
                pad.wButtons |= XINPUT_GAMEPAD_X;
            if (f >= 240 && f < 420 && f % 30 < 6)
                pad.wButtons |= XINPUT_GAMEPAD_B;
            if (f >= 420 && f < 900 && f % 180 < 90)
                pad.sThumbLX = user ? -25000 : 25000, pad.sThumbLY = 8000;
            if (f >= 420 && f < 900 && f % 120 < 6)
                pad.wButtons |= XINPUT_GAMEPAD_X;
            if (f >= 1020 && f < 1026)
                pad.wButtons |= XINPUT_GAMEPAD_B;
            return pad;
        }
        int s = step - int(user) * 17, c = s % 240;
        if (s % 1800 < 420)
        {
            if (c > 60 && c < 100)
                pad.sThumbLX = user ? -20000 : 20000, pad.sThumbLY = 12000;
            if (c > 120 && c < 128)
                pad.wButtons |= XINPUT_GAMEPAD_A;
        }
        else
        {
            int t = s % 1800;
            if (c % 30 < 6 && t < 900)
                pad.wButtons |= XINPUT_GAMEPAD_X;
            if (t >= 900 && t < 1100 && c % 40 < 6)
                pad.wButtons |= XINPUT_GAMEPAD_B;
            if (t > 1100 && c < 120)
                pad.sThumbLX = 25000, pad.sThumbLY = user ? 25000 : -25000;
        }
        return pad;
    }

    // Between steps nothing may still be loading, or it would arrive on a step that depends on the machine.
    void WaitForLoads()
    {
        // This update's sound: 48000 / 60 samples, in frames of 256.
        static uint64_t updates = 0;
        audio::StepClockTo(++updates * 800 / 256);
        auto start = std::chrono::steady_clock::now();
        while (!audio::StepClockCaughtUp() || BusyLoaderThread())
        {
            if (std::chrono::steady_clock::now() - start > std::chrono::seconds(10))
            {
                Log("[sim] step %d: thread 0x%08X never went idle", g_step, BusyLoaderThread());
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    bool Pointer(uint32_t p) { return (p >= 0x40000000 && p < 0x7F000000) || (p >= 0xA0000000 && p < 0xC0000000); }

    uint64_t ClockUs() { return CLOCK_BASE_US + uint64_t(std::max(g_step, 0)) * STEP_US; }

    uint32_t CrashActor(uint32_t index)
    {
        uint32_t crash = mp::PlayerCrash(index);
        uint32_t physics = crash ? LoadBE32(crash + 0xDC) : 0;
        uint32_t actor = Pointer(physics) ? LoadBE32(physics + 96) : 0;
        return Pointer(actor) ? actor : 0;
    }

    // Every actor in the global room and the loaded rooms.
    template <class Fn> void ForEachActor(Fn&& fn)
    {
        uint32_t sm = mp::StreamManager();
        if (!sm || !LoadBE32(sm + 636))
            return;
        auto room = [&](uint32_t r) {
            for (uint32_t p = LoadBE32(r + 344); p && p < LoadBE32(r + 348); p += 4)
                if (uint32_t actor = LoadBE32(p); Pointer(actor))
                    fn(actor);
        };
        room(sm + 36);
        for (uint32_t p = LoadBE32(sm + 20); p && p < LoadBE32(sm + 24); p += 4)
            room(LoadBE32(p));
    }

    // Both players spawned and no actor has come or gone for a while.
    bool Ready()
    {
        size_t actors = 0;
        ForEachActor([&](uint32_t) { ++actors; });
        g_settled = actors == g_actors ? g_settled + 1 : 0;
        g_actors = actors;
        return g_settled >= SETTLED && ::boot::Gameplay() && mp::PlayerOnFoot(0) && mp::PlayerOnFoot(1) && CrashActor(0) && CrashActor(1);
    }

    void Seed()
    {
        g_rand = 1;
        for (size_t i = 0; i < std::size(RANDOM_STATES); ++i)
        {
            StoreBE32(RANDOM_STATES[i], 0x12345678 + uint32_t(i));
            StoreBE32(RANDOM_STATES[i] + 4, 0x9ABCDEF1 + uint32_t(i));
        }
    }

    void Start()
    {
        g_step = 0;
        Seed();
        const char* dir = getenv("CRASH_SCREENSHOT_DIR");
        g_out = fopen((std::string(dir && *dir ? dir : ".") + "/sim_state.txt").c_str(), "w");
        Log("[sim] counting from here, %zu actors, after %d held updates", g_actors, g_heldUpdates);
    }

    // Every actor's name and transform, in any order: equal on both machines while they are in step.
    uint64_t ActorSum()
    {
        uint64_t sum = 14695981039346656037ull ^ g_rand;
        uint64_t count = 0;
        ForEachActor([&](uint32_t actor) {
            uint32_t transform = LoadBE32(actor + 44);
            if (!Pointer(transform))
                return;
            ++count;
            uint64_t h = 14695981039346656037ull;
            for (uint32_t o = 8; o < 16; o += 4)
            {
                h ^= LoadBE32(actor + o);
                h *= 1099511628211ull;
            }
            for (uint32_t o = 0; o < 64; o += 4)
            {
                h ^= LoadBE32(transform + o);
                h *= 1099511628211ull;
            }
            sum ^= h + 0x9e3779b97f4a7c15ull + (sum << 6) + (sum >> 2);
        });
        sum ^= count + 0x9e3779b97f4a7c15ull + (sum << 6) + (sum >> 2);
        return sum;
    }

    // One line per actor that changed: its transform's 16 words.
    void Write(uint8_t* base)
    {
        std::map<uint64_t, std::string> now;
        ForEachActor([&](uint32_t actor) {
            uint32_t transform = LoadBE32(actor + 44);
            if (!Pointer(transform))
                return;
            std::string words;
            for (uint32_t o = 0; o < 64; o += 4)
            {
                char text[10];
                snprintf(text, sizeof(text), " %08X", LoadBE32(transform + o));
                words += text;
            }
            now[(uint64_t(LoadBE32(actor + 8)) << 32) | LoadBE32(actor + 12)] = words;
        });
        if (now.empty())
            return;
        fprintf(g_out, "S %d rand %08X actors %zu players %llX %llX\n", g_step, g_rand, now.size(),
                (unsigned long long)((uint64_t(LoadBE32(CrashActor(0) + 8)) << 32) | LoadBE32(CrashActor(0) + 12)),
                (unsigned long long)((uint64_t(LoadBE32(CrashActor(1) + 8)) << 32) | LoadBE32(CrashActor(1) + 12)));
        for (auto& [name, words] : now)
            if (auto it = g_last.find(name); it == g_last.end() || it->second != words)
                fprintf(g_out, "%016llX%s\n", (unsigned long long)name, words.c_str());
        for (auto& [name, words] : g_last)
            if (!now.count(name))
                fprintf(g_out, "%016llX gone\n", (unsigned long long)name);
        g_last = std::move(now);
        if (g_step % 60 == 0)
            fflush(g_out);
    }
}

PPC_FUNC(sub_823D33C0)
{
    if (!mp::sim::Enabled() || (g_step < 0 && !g_held))
    {
        __imp__sub_823D33C0(ctx, base);
        return;
    }
    g_rand = g_rand * 214013u + 2531011u;
    ctx.r3.u64 = (g_rand >> 16) & 0x7FFF;
}

// The counter behind all of the game's clocks and timers: inside a step, it counts steps.
PPC_FUNC(sub_823E8988)
{
    uint32_t out = ctx.r3.u32;
    __imp__sub_823E8988(ctx, base);
    if (t_step)
    {
        uint64_t frequency = (uint64_t(LoadBE32(COUNTER_FREQUENCY)) << 32) | LoadBE32(COUNTER_FREQUENCY + 4);
        uint64_t ticks = uint64_t(double(ClockUs()) * 1e-6 * double(frequency));
        StoreBE32(out, uint32_t(ticks >> 32));
        StoreBE32(out + 4, uint32_t(ticks));
    }
}

// Each machine draws from behind its own player in the direction of the game's one camera: the stick means what
// it means to the simulation, and the camera object is put back byte for byte, so nothing else can tell.
// The second camera (CRASH_SIM_CAMERAS=1). The level's script makes its camera with newActor; a second one
// takes another of CCameraManager's four slots. Each is told only of its player's interest, and what each
// writes to the one view camera is kept apart: the game reads the first camera's, each copy draws its own.
namespace
{
    constexpr uint32_t CAMERA_SLOTS = 420, CAMERA_END = 436, BEHAVIOUR_ACTOR = 28, INTEREST_VTABLE = 0x8200DB6C;
    bool g_twoCameras = false, g_viewKept[2]{};
    uint8_t g_views[2][CAMERA_SIZE], g_viewBefore[CAMERA_SIZE];
    std::map<uint32_t, uint32_t> g_inputs;  // a character's input -> its actor

    bool TwoCamerasWanted()
    {
        static const bool wanted = [] {
            const char* e = getenv("CRASH_SIM_CAMERAS");
            return e && *e && atoi(e);
        }();
        return wanted && mp::sim::Enabled();
    }
    uint32_t Manager(int index) { return LoadBE32(0x824A7A24 + 28 + 4 * index); }
    uint32_t ViewCamera()
    {
        uint32_t render = Manager(12), camera = render ? LoadBE32(render + MANAGER_CAMERA) : 0;
        return camera >= 0x82000000 ? camera : 0;
    }
}

extern "C" PPC_FUNC(__imp__sub_821B2830);  // CCameraManager: a camera interest (id, actor, behaviour), told to every camera
PPC_EXTERN_FUNC(sub_821B2950);             // ... and taken out

PPC_FUNC(sub_821B2830)
{
    uint32_t manager = ctx.r3.u32, actor = ctx.r5.u32;
    int player = -1;
    if (g_twoCameras && LoadBE32(manager + CAMERA_END) - (manager + CAMERA_SLOTS) == 8)
        for (int i = 0; i < 2; ++i)
            if (actor && actor == CrashActor(i))
                player = i;
    if (player < 0)
    {
        __imp__sub_821B2830(ctx, base);
        return;
    }
    // Only its player's camera in the list while it is told.
    uint32_t first = LoadBE32(manager + CAMERA_SLOTS), end = LoadBE32(manager + CAMERA_END);
    StoreBE32(manager + CAMERA_SLOTS, LoadBE32(manager + CAMERA_SLOTS + player * 4));
    StoreBE32(manager + CAMERA_END, manager + CAMERA_SLOTS + 4);
    __imp__sub_821B2830(ctx, base);
    StoreBE32(manager + CAMERA_SLOTS, first);
    StoreBE32(manager + CAMERA_END, end);
}

// The level's camera.blua makes the camera (held by CCameraManager at +412 until it has run). It runs a second
// time here with the name changed as Lua reads it, so the second camera is made where and when the first is.
extern "C" PPC_FUNC(__imp__sub_822318C0);  // runs a loaded script
extern "C" PPC_FUNC(__imp__sub_8224DB10);  // its lua_Reader: the next piece of the script, its size at r5

namespace
{
    thread_local bool t_secondCamera = false;
}

PPC_FUNC(sub_8224DB10)
{
    uint32_t sizeAt = ctx.r5.u32;
    __imp__sub_8224DB10(ctx, base);
    uint32_t piece = ctx.r3.u32, size = t_secondCamera && piece ? LoadBE32(sizeAt) : 0;
    for (uint32_t at = piece; size >= 8 && size < 0x10000 && at <= piece + size - 8; ++at)
        if (!memcmp(base + at, "Camera1", 8))
        {
            base[at + 6] = '2';  // the script is released after this run
            Log("[sim] second camera script: renamed");
        }
}

// CCameraBehaviourController::vf06 (controller, actor): whose behaviour each controller is.
extern "C" PPC_FUNC(__imp__sub_820E0320);

namespace
{
    std::map<uint32_t, uint32_t> g_controllers;  // camera controller -> its actor
}

PPC_FUNC(sub_820E0320)
{
    if (TwoCamerasWanted())
        g_controllers[ctx.r3.u32] = ctx.r4.u32;
    __imp__sub_820E0320(ctx, base);
}

PPC_FUNC(sub_822318C0)
{
    uint32_t script = ctx.r4.u32, cameras = TwoCamerasWanted() ? Manager(4) : 0;
    if (!cameras || !script || script != LoadBE32(cameras + 412))
    {
        __imp__sub_822318C0(ctx, base);
        return;
    }
    PPCContext again = ctx;
    __imp__sub_822318C0(ctx, base);
    t_secondCamera = true;
    __imp__sub_822318C0(again, base);
    t_secondCamera = false;
    Log("[sim] camera script run again: %u camera(s)", (LoadBE32(cameras + CAMERA_END) - (cameras + CAMERA_SLOTS)) / 4);
}

namespace
{
    // Once counting: both players' interests given again, each to its own camera.
    void SplitInterests(PPCContext& ctx, uint8_t* base)
    {
        uint32_t manager = Manager(4);
        g_twoCameras = manager && LoadBE32(manager + CAMERA_END) - (manager + CAMERA_SLOTS) == 8;
        for (int i = 0; g_twoCameras && i < 2; ++i)
        {
            uint32_t actor = CrashActor(i), controller = actor ? LoadBE32(actor + 0x1C) : 0, interest = 0;
            for (uint32_t o = 0; Pointer(controller) && o < 0x400 && !interest; o += 4)
                if (uint32_t b = LoadBE32(controller + o); Pointer(b) && LoadBE32(b) == INTEREST_VTABLE && LoadBE32(b + BEHAVIOUR_ACTOR) == actor)
                    interest = b;
            Log("[sim] player %d's camera interest %08X", i + 1, interest);
            if (!interest || !(*g_memory.Translate(interest + 0x3C) & 0x40))
                continue;
            PPCContext call = ctx;
            call.r3.u64 = manager;
            call.r4.u64 = LoadBE32(interest + 0x38);
            call.r5.u64 = actor;
            call.r6.u64 = interest;
            PPCContext again = call;
            sub_821B2950(call, base);
            sub_821B2830(again, base);
        }
    }

    // 0 or 1: which camera a behaviour belongs to (-1: neither).
    int CameraOf(uint32_t behaviour)
    {
        auto it = g_controllers.find(behaviour);
        uint32_t manager = Manager(4), actor = it == g_controllers.end() ? 0 : it->second;
        for (int i = 0; manager && actor && i < 2; ++i)
            if (LoadBE32(manager + CAMERA_SLOTS + i * 4) == actor)
                return i;
        return -1;
    }
}

extern "C" PPC_FUNC(__imp__sub_820919F0);
extern "C" PPC_FUNC(__imp__sub_82090B20);
extern "C" PPC_FUNC(__imp__sub_822586C0);

static bool TraceDelete()
{
    static const bool on = getenv("SIM_TRACE_DELETE") != nullptr;
    return on;
}

// CRASH_MP_DESTROY_PROBE=1: one line per actor removal (sub_820919F0 requests, sub_82090B20 destructors).
static bool DestroyProbe()
{
    static const bool on = [] {
        const char* e = getenv("CRASH_MP_DESTROY_PROBE");
        return e && strcmp(e, "1") == 0;
    }();
    return on;
}

static float DestroyProbeFloat(uint32_t at)
{
    uint32_t bits = LoadBE32(at);
    float value;
    memcpy(&value, &bits, 4);
    return value;
}

// named: false for the destructor, whose name fields may already be overwritten (logged as zeros).
static void LogDestroyProbe(const char* hook, uint32_t actor, uint32_t r4, bool named, uintptr_t caller)
{
    uint64_t name = named ? (uint64_t(LoadBE32(actor + 8)) << 32) | LoadBE32(actor + 12) : 0;
    uint32_t classRef = LoadBE32(actor + 0x1C);
    uint32_t cls = Pointer(classRef) ? LoadBE32(classRef) : 0;
    uint32_t transform = LoadBE32(actor + 44);
    float x = 0.0f, y = 0.0f, z = 0.0f;
    if (Pointer(transform))
    {
        x = DestroyProbeFloat(transform + 48);
        y = DestroyProbeFloat(transform + 52);
        z = DestroyProbeFloat(transform + 56);
    }
    char where[160];
    diag::DescribeHostAddress(caller, where, sizeof(where));
    Log("[mp][destroy] hook=%s actor=%08X name=%08X%08X r4=%u flags=%02X class=%08X at=(%.1f,%.1f,%.1f) caller=%s",
        hook, actor, uint32_t(name >> 32), uint32_t(name), r4, unsigned(*g_memory.Translate(actor + 52)), cls, x, y, z, where);
}

PPC_FUNC(sub_820919F0)
{
    uint32_t actor = ctx.r3.u32;
    if (mp::Online() && Pointer(actor))
        mp::net::ActorDeleted(base, actor);
    if (DestroyProbe() && Pointer(actor))
        LogDestroyProbe("delete", actor, ctx.r4.u32, true, uintptr_t(__builtin_return_address(0)));
    if (TraceDelete() && g_step >= 0 && Pointer(actor))
    {
        uint64_t name = (uint64_t(LoadBE32(actor + 8)) << 32) | LoadBE32(actor + 12);
        Log("[sim] delete-request step %d actor %08X name %016llX r4 %u b52 %02X lr %08X", g_step, actor,
            (unsigned long long)name, ctx.r4.u32, *g_memory.Translate(actor + 52), GuestLR(ctx));
        diag::LogGuestRegisters(&ctx);
        if (name == 0xA724A8A45E6209F3ULL || name == 0xA724A8A45E6209F0ULL)
        {
            uint32_t sm = LoadBE32(0x824FBFE8), L = sm ? LoadBE32(sm + 1056) : 0;
            Log("[sim] lua state %08X", L);
            if (Pointer(L))
            {
                uint32_t ci = LoadBE32(L + 20);
                for (int k = 0; k < 5 && Pointer(ci); ++k, ci -= 16)
                {
                    uint32_t base = LoadBE32(ci), func = LoadBE32(ci + 4), pc = LoadBE32(ci + 8), nr = LoadBE32(ci + 12);
                    uint32_t typ = Pointer(base) && Pointer(base - 8) ? LoadBE32(base - 8) : 0;
                    uint32_t cl = Pointer(base) && Pointer(base - 4) ? LoadBE32(base - 4) : 0;
                    Log("[sim] lua ci%d %08X base %08X func %08X pc %08X nr %u typ %u cl %08X", k, ci, base, func, pc, nr, typ, cl);
                    if (Pointer(cl) && Pointer(cl + 12) && *g_memory.Translate(cl + 6) == 0)
                    {
                        uint32_t proto = LoadBE32(cl + 12);
                        if (Pointer(proto))
                        {
                            uint32_t code = LoadBE32(proto + 12), lines = LoadBE32(proto + 52);
                            int line = -1;
                            if (Pointer(code) && Pointer(lines))
                            {
                                int idx = int32_t(pc - code) / 4 - 1;
                                if (idx >= 0 && idx < 100000)
                                    line = int32_t(__builtin_bswap16(*reinterpret_cast<uint16_t*>(g_memory.Translate(lines + 2 * idx))));
                            }
                            Log("[sim] lua proto %08X code %08X pc %08X line %d", proto, code, pc, line);
                            uint32_t karr = LoadBE32(proto + 8);
                            for (int i = 0; i < 16 && Pointer(karr); ++i)
                            {
                                uint32_t tt = LoadBE32(karr + i * 8), v = LoadBE32(karr + i * 8 + 4);
                                if (tt == 4 && Pointer(v))
                                {
                                    uint32_t len = LoadBE32(v + 12);
                                    const uint8_t* q = g_memory.Translate(v + 16);
                                    char buf[160]; int n = 0;
                                    for (uint32_t j = 0; j < len && j < 150 && n < (int)sizeof(buf) - 1; ++j)
                                        buf[n++] = (q[j] >= 32 && q[j] < 127) ? char(q[j]) : '.';
                                    buf[n] = 0;
                                    Log("[sim] lua k[%d] str len %u: %s", i, len, buf);
                                }
                                else
                                {
                                    Log("[sim] lua k[%d] tt %u val %08X", i, tt, v);
                                }
                            }
                            uint32_t instr = LoadBE32(pc - 4);
                            Log("[sim] lua call instr %08X op %u A %u B %u C %u", instr, instr & 63,
                                (instr >> 24) & 255, (instr >> 15) & 511, (instr >> 6) & 511);
                        }
                    }
                }
            }
        }
    }
    __imp__sub_820919F0(ctx, base);
}

PPC_FUNC(sub_82090B20)
{
    uint32_t actor = ctx.r3.u32;
    if (DestroyProbe() && Pointer(actor))
        LogDestroyProbe("dtor", actor, ctx.r4.u32, LoadBE32(actor) == 0x820007A4, uintptr_t(__builtin_return_address(0)));
    if (TraceDelete() && g_step >= 0 && Pointer(actor))
    {
        uint64_t name = (uint64_t(LoadBE32(actor + 8)) << 32) | LoadBE32(actor + 12);
        Log("[sim] destroy step %d actor %08X name %016llX lr %08X", g_step, actor, (unsigned long long)name, GuestLR(ctx));
        diag::LogGuestRegisters(&ctx);
    }
    __imp__sub_82090B20(ctx, base);
}

PPC_FUNC(sub_822586C0)
{
    uint32_t room = ctx.r3.u32;
    if (TraceDelete() && g_step >= 0 && Pointer(room))
    {
        for (uint32_t p = LoadBE32(room + 344); p && p < LoadBE32(room + 348); p += 4)
            if (uint32_t actor = LoadBE32(p); Pointer(actor) && (*g_memory.Translate(actor + 52) & 0x40))
            {
                uint64_t name = (uint64_t(LoadBE32(actor + 8)) << 32) | LoadBE32(actor + 12);
                Log("[sim] room-purge step %d room %08X actor %08X name %016llX", g_step, room, actor, (unsigned long long)name);
            }
    }
    __imp__sub_822586C0(ctx, base);
}


namespace mp::sim
{
    void CameraBegin(uint8_t* base, uint32_t behaviour)
    {
        uint32_t camera = g_twoCameras ? ViewCamera() : 0;
        if (!camera)
            return;
        memcpy(g_viewBefore, base + camera, CAMERA_SIZE);
        // The second camera goes on from where it was, not from where the first one is.
        if (CameraOf(behaviour) == 1 && g_viewKept[1])
            memcpy(base + camera, g_views[1], CAMERA_SIZE);
    }

    void CameraEnd(uint8_t* base, uint32_t behaviour, uint32_t phase)
    {
        (void)phase;
        uint32_t camera = g_twoCameras ? ViewCamera() : 0;
        int which = camera ? CameraOf(behaviour) : -1;
        if (which < 0)
            return;
        memcpy(g_views[which], base + camera, CAMERA_SIZE);
        g_viewKept[which] = true;
        if (which == 1)
            memcpy(base + camera, g_viewBefore, CAMERA_SIZE);  // the game reads the first camera's
    }

    void NoteInput(uint32_t input, uint32_t actor)
    {
        if (g_twoCameras && input)
            g_inputs[input] = actor;
    }

    bool StickBegin(uint8_t* base, uint32_t input)
    {
        uint32_t camera = g_viewKept[1] ? ViewCamera() : 0;
        auto it = g_inputs.find(input);
        if (!camera || it == g_inputs.end() || it->second != CrashActor(1))
            return false;
        memcpy(g_viewBefore, base + camera, CAMERA_SIZE);
        memcpy(base + camera, g_views[1], CAMERA_SIZE);
        return true;
    }

    void StickEnd(uint8_t* base)
    {
        if (uint32_t camera = ViewCamera())
            memcpy(base + camera, g_viewBefore, CAMERA_SIZE);
    }
}

// The cull pass marks drawables culled by the active camera (bit 6 of drawable+336). That bit blocks
// IsFadeComplete (ExitWhenFaded) and skips drawable update/draw, so per-player follow view would make
// fade completion depend on who is looking. During follow-view draw: force visibility so updates run,
// and snapshot/restore bit 6 so the camera-dependent cull flag does not leak into sim state.
PPC_FUNC(sub_82254AC0)
{
    if (t_followDraw)
    {
        ctx.r3.u64 = 1;
        return;
    }
    __imp__sub_82254AC0(ctx, base);
}

PPC_FUNC(sub_82256EC0)
{
    if (!t_followDraw)
    {
        __imp__sub_82256EC0(ctx, base);
        return;
    }
    uint32_t start = ctx.r5.u32 ? LoadBE32(ctx.r5.u32) : 0;
    uint32_t end = ctx.r5.u32 ? LoadBE32(ctx.r5.u32 + 4) : 0;
    std::vector<std::pair<uint32_t, uint8_t>> saved;
    if (Pointer(start) && Pointer(end) && end >= start && end - start < 0x40000)
    {
        saved.reserve((end - start) / 4);
        for (uint32_t p = start; p < end; p += 4)
        {
            uint32_t obj = LoadBE32(p);
            if (Pointer(obj))
            {
                uint8_t* b = g_memory.Translate(obj + 336);
                saved.push_back({obj, *b});
            }
        }
    }
    PPCContext call = ctx;
    call.r7.u64 = 0; // don't skip objects already marked culled
    __imp__sub_82256EC0(call, base);
    ctx = call;
    for (auto& [obj, b336] : saved)
    {
        if (!Pointer(obj)) continue;
        uint8_t* cur = g_memory.Translate(obj + 336);
        *cur = (*cur & 0xBF) | (b336 & 0x40);
    }
}

PPC_FUNC(sub_82225AD0)
{
    static const int viewer = [] {
        const char* e = getenv("CRASH_SIM_VIEW");  // the player this copy follows: 0 or 1
        if (e && *e)
            return atoi(e);
        return mp::lockstep::Enabled() ? mp::lockstep::Player() : -1;  // else the shared camera
    }();
    const bool follow = viewer >= 0 && g_step >= 0;
    uint32_t camera = follow ? LoadBE32(ctx.r3.u32 + MANAGER_CAMERA) : 0;
    if (camera >= 0x82000000 && g_viewKept[viewer & 1])
    {
        uint8_t shared[CAMERA_SIZE];
        memcpy(shared, base + camera, sizeof(shared));
        memcpy(base + camera, g_views[viewer & 1], sizeof(shared));
        t_followDraw = true;
        __imp__sub_82225AD0(ctx, base);
        t_followDraw = false;
        memcpy(base + camera, shared, sizeof(shared));
        return;
    }
    uint32_t actors[2]{};
    if (camera >= 0x82000000 && mp::PlayerOnFoot(viewer & 1))
        for (int i = 0; i < 2; ++i)
            actors[i] = CrashActor(i);
    uint32_t transforms[2] = {actors[0] ? LoadBE32(actors[0] + 44) : 0, actors[1] ? LoadBE32(actors[1] + 44) : 0};
    if (!Pointer(transforms[0]) || !Pointer(transforms[1]))
    {
        __imp__sub_82225AD0(ctx, base);
        return;
    }
    auto load = [](uint32_t at) {
        uint32_t bits = LoadBE32(at);
        float value;
        memcpy(&value, &bits, 4);
        return value;
    };
    uint8_t saved[CAMERA_SIZE];
    memcpy(saved, base + camera, sizeof(saved));
    for (int k = 0; k < 3; ++k)
    {
        float own = load(transforms[viewer & 1] + 48 + k * 4) + (k == 1 ? VIEW_HEIGHT : 0.0f);
        float moved = own - load(camera + CAMERA_DIRECTION + k * 4) * VIEW_DISTANCE;
        uint32_t bits;
        memcpy(&bits, &moved, 4);
        StoreBE32(camera + CAMERA_POSITION + k * 4, bits);
    }
    PPCContext update = ctx;
    update.r3.u64 = camera;
    sub_822F2060(update, base);  // VectorCamera: the matrices from position, direction and up
    t_followDraw = true;
    __imp__sub_82225AD0(ctx, base);
    t_followDraw = false;
    memcpy(base + camera, saved, sizeof(saved));
}

PPC_FUNC(sub_821FC198)
{
    if (!mp::sim::Enabled())
    {
        __imp__sub_821FC198(ctx, base);
        return;
    }
    static double owed = 0;
    owed += ctx.f1.f64;
    if (owed < STEP)
        return;
    owed = std::min(owed - STEP, 0.05);
    ctx.f1.f64 = double(float(STEP) * 1.0001f);  // a hair over, so every call updates
    StoreBE32(ctx.r3.u32 + STEP_TIME, 0);
    if (g_step < 0 && ::boot::LevelStarted())
    {
        if (!g_held)
        {
            g_held = true;
            Seed();
            Log("[sim] level loading: time stands still");
            // These have run through the menus, however long each machine spent there.
            StoreBE32(GAME_TIME, FIXED_GAME_TIME);  // the same on every machine, and ahead: going back froze a fade
            StoreBE32(COLLISION_TURN, 0);
            StoreBE32(ctx.r3.u32 + UPDATE_COUNT, 0);
        }
        // Ready() first turns true at a moment that depends on the machine (the game's "gameplay ready" counts pad
        // reads): start on a fixed update instead, well after it.
        if (Ready() && g_heldUpdates >= START_AFTER)
        {
            // Both machines in the level. They may have been held a different time: count from the same numbers.
            if (mp::lockstep::Enabled() && mp::lockstep::WaitForPeer())
            {
                StoreBE32(COLLISION_TURN, 0);
                StoreBE32(ctx.r3.u32 + UPDATE_COUNT, 0);
                g_updates = 100000;
            }
            Start();
        }
    }
    bool held = g_held && g_step < 0;
    g_heldUpdates += held;
    uint32_t threshold = LoadBE32(UPDATE_THRESHOLD);
    if (held)
    {
        uint32_t bits;
        memcpy(&bits, &HELD_STEP, 4);
        StoreBE32(UPDATE_THRESHOLD, bits);
        ctx.f1.f64 = double(HELD_STEP) * 2;
    }
    ++g_updates;
    t_step = g_step >= 0 || held;
    if (t_step)
        WaitForLoads();
    if (g_step >= 0)
    {
        XINPUT_GAMEPAD pads[2];
        if (mp::lockstep::Enabled())
        {
            // CRASH_LOCKSTEP_SCRIPT=1 (tests): this player presses what the bench would press for it.
            static const bool scripted = getenv("CRASH_LOCKSTEP_SCRIPT") != nullptr;
            int me = mp::lockstep::Player();
            XINPUT_GAMEPAD local;
            {
                std::lock_guard<std::mutex> lock(g_padMutex);
                local = scripted ? ScriptedPad(g_step + mp::lockstep::Delay(), me) : g_localPad;
            }
            mp::lockstep::Exchange(g_step, local, pads);  // waits for the other side: not under the lock
        }
        else
            for (uint32_t user = 0; user < 2; ++user)
                pads[user] = ScriptedPad(g_step, user);
        std::lock_guard<std::mutex> lock(g_padMutex);
        g_pads[0] = pads[0];
        g_pads[1] = pads[1];
        g_padsSet = true;
    }
    if (g_step == 1 && TwoCamerasWanted())
        SplitInterests(ctx, base);
    if (g_step >= 0)
        HoldLoaders(CurrentKThread());
    __imp__sub_821FC198(ctx, base);
    HoldLoaders(0);
    if (held)
        StoreBE32(UPDATE_THRESHOLD, threshold);
    t_step = false;
    // CRASH_SIM_SHOTS="1200,1500": a screenshot at those steps, so both copies show the same moment, and what
    // each player controls there (its Crash, or the titan it rides).
    if (const char* list = g_step >= 0 ? getenv("CRASH_SIM_SHOTS") : nullptr)
        if ((std::string(",") + list + ",").find("," + std::to_string(g_step) + ",") != std::string::npos)
        {
            input::RequestShot();
            for (uint32_t i = 0; i < 2; ++i)
            {
                uint32_t crash = mp::PlayerCrash(i), actor = CrashActor(i), at = actor ? LoadBE32(actor + 44) : 0;
                float p[3]{};
                for (int k = 0; Pointer(at) && k < 3; ++k)
                {
                    uint32_t bits = LoadBE32(at + 48 + k * 4);
                    memcpy(&p[k], &bits, 4);
                }
                Log("[sim] shot at step %d: player %u crash %08X controls %08X at %.2f %.2f %.2f", g_step, i + 1, crash, actor, p[0], p[1], p[2]);
            }
        }
    if (g_step >= 0 && g_out)
    {
        Write(base);
        if (mp::lockstep::Enabled() && g_step % 60 == 0)
            mp::lockstep::Checksum(g_step, ActorSum());
        ++g_step;
    }
}

namespace mp::sim
{
    int Step() { return g_step; }

    uint64_t Ms() { return g_updates * 1000 / 60; }

    void NoteThread(uint32_t kthread, uint32_t start, uint32_t context)
    {
        if (!Enabled())
            return;
        // radcore's threads hold what they run at +12 of their context: its class, from the RTTI (the audio
        // threads stop between steps because the audio clock is stepped, but for the two streamers, which poll). 0x82281B38 starts two workers.
        std::string type;
        uint32_t object = Pointer(context) ? LoadBE32(context + 12) : 0;
        uint32_t vtable = Pointer(object) ? LoadBE32(object) : 0;
        if (vtable >= 0x82000400 && vtable < 0x82480000)
            if (uint32_t locator = LoadBE32(vtable - 4); locator >= 0x82000400 && locator < 0x82530000)
                if (uint32_t info = LoadBE32(locator + 12); info >= 0x82000400 && info < 0x82530000)
                    type = reinterpret_cast<const char*>(g_memory.Translate(info + 8));
        bool loads = start == 0x82281B38;
        for (const char* name : {"DriveThread@core", "TaskThread@om", "ClipLoadThread@CSoundResourceManager", "RenderThread@RendererImpl"})
            loads |= type.find(name) != std::string::npos;
        if (loads)
        {
            NoteLoaderThread(kthread);
            Log("[sim] loader thread 0x%08X (%s, start 0x%08X)", kthread, type.c_str(), start);
        }
    }

    bool Enabled()
    {
        static const bool on = [] {
            const char* e = getenv("CRASH_SIM");
            return (e && atoi(e) != 0) || mp::lockstep::Enabled();
        }();
        return on;
    }

    // The moves' numbers in their trees, with the camera of that step (for a diff that goes wrong).
    void Action(uint32_t context, uint32_t node, uint32_t exit)
    {
        if (!Enabled() || g_step < 0 || !g_out || !Pointer(context) || !Pointer(node))
            return;
        uint32_t actor = LoadBE32(context + 16);
        if (!Pointer(actor))
            return;
        uint32_t render = LoadBE32(0x824A7A24 + 28 + 4 * 12), camera = render ? LoadBE32(render + 356) : 0;
        fprintf(g_out, "N %d %016llX %u %u %08X %08X\n", g_step, (unsigned long long)((uint64_t(LoadBE32(actor + 8)) << 32) | LoadBE32(actor + 12)),
                LoadBE32(node + 32) & 0xFFFF, Pointer(exit) ? LoadBE32(exit + 32) & 0xFFFF : 0,
                camera ? LoadBE32(camera + 228) : 0, camera ? LoadBE32(camera + 236) : 0);
    }

    // The pads the current step plays: fixed when it begins, since the game also reads them between
    // steps, at moments that depend on the machine.
    void Pad(uint32_t user, void* gamepad)
    {
        if (!Enabled() || user > 1)
            return;
        std::lock_guard<std::mutex> lock(g_padMutex);
        if (user == 0)
            g_localPad = *static_cast<XINPUT_GAMEPAD*>(gamepad);  // what this machine's player presses
        if (g_padsSet)
            *static_cast<XINPUT_GAMEPAD*>(gamepad) = g_pads[user];
    }
}

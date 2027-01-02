#include "mp_test.h"
#include "mp.h"
#include "mp_menu.h"
#include "mp_objectives.h"
#include "mp_watch.h"
#include "../dev/dev_tools.h"
#include "../diagnostics.h"
#include "../kernel/input.h"
#include "../kernel/memory.h"
#include "../kernel/xinput_types.h"
#include <map>
#include <ppc_config.h>
#include "../cpu/ppc_registers.h"


#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
    using mp::testapi::Actor;

    // Times are virtual ticks of 60 a second, derived from the clock (mp::GameMs), so they stay right at any frame
    // rate (30, 60, 120). A tick can be skipped or repeated between two calls: "exact tick" checks use Passed().
    constexpr uint64_t FPS = 60;
    constexpr uint64_t PULSE = 4;       // a one-frame input pulse: lasts two game frames even at 30 frames a second
    constexpr uint64_t kNever = ~uint64_t(0);
    constexpr uint64_t SETTLE = 90;     // before a checkpoint: the two worlds catch up with the last action
    constexpr uint64_t EXIT_AFTER = 3 * FPS;

    // Controller classes (private/symbols/rtti.json).
    constexpr uint32_t NPC = 0x82017B04, JACKABLE = 0x82017B8C, FODDER = 0x82017D5C, STRONG = 0x82017E5C,
                       BEAR = 0x82017F0C, CAPTAIN = 0x82017CDC, BOSS = 0x82017C5C, COLLECTABLE = 0x82016A6C,
                       BREAKABLE = 0x82016794, SHOOTER = 0x82017DDC;

    bool IsKind(const std::string& kind, uint32_t c)
    {
        bool titan = c == JACKABLE || c == STRONG || c == BEAR || c == CAPTAIN || c == SHOOTER;
        if (kind == "titan" || kind == "ridden")  // ridden: one with a player on it
            return titan;
        if (kind == "enemy")
            return titan || c == FODDER || c == NPC || c == BOSS;
        if (kind == "fodder")
            return c == FODDER;
        if (kind == "boss")
            return c == BOSS;
        if (kind == "pickup")
            return c == COLLECTABLE;
        if (kind == "breakable")
            return c == BREAKABLE;
        if (kind == "interactable")
            return c == 0x8201740C;
        return false;
    }

    enum class Status { Running, Ok, Failed, Timeout };

    struct Command
    {
        std::string text;
        std::vector<std::string> words;
    };

    Command Parse(const std::string& line)
    {
        Command c{ line, {} };
        std::istringstream in(line);
        std::string word;
        while (in >> word)
            c.words.push_back(word);
        return c;
    }

    const std::string& Word(const Command& c, size_t i)
    {
        static const std::string empty;
        return i < c.words.size() ? c.words[i] : empty;
    }

    float Number(const Command& c, size_t i, float otherwise)
    {
        return i < c.words.size() ? float(atof(c.words[i].c_str())) : otherwise;
    }

    // The text after the first `skip` words (Lua code).
    std::string Rest(const std::string& text, size_t skip)
    {
        size_t at = 0;
        for (size_t i = 0; i < skip && at != std::string::npos; ++i)
        {
            at = text.find_first_not_of(" \t", at);
            at = text.find_first_of(" \t", at);
        }
        return at == std::string::npos ? std::string() : text.substr(text.find_first_not_of(" \t", at));
    }

    // Whether a multiple of period was passed between the tick of the previous call (prev, kNever at the first) and
    // now. Fires once per multiple at any frame rate, and never twice within one tick.
    bool Passed(uint64_t prev, uint64_t now, uint64_t period)
    {
        return prev == kNever || now / period != prev / period;
    }

    // One running command: where it is and what it remembers.
    struct Run
    {
        Command command;
        uint64_t started = 0;
        uint64_t lastAge = kNever;  // the age at the previous call (Passed)
        int phase = 0;
        uint64_t target = 0;  // the raw name of the actor being collected
        uint32_t id = 0;      // the client's answer awaited
        std::string detail;
    };

    struct State
    {
        uint64_t frame = 0;
        uint64_t zeroMs = 0;  // the clock at the first tick
        bool loaded = false;
        std::vector<Command> script;
        std::string scenario;
        // host
        size_t next = 0;
        bool running = false;
        Run run;
        bool clientHello = false;
        uint64_t helloAt = 0;
        uint32_t commandId = 0, awaiting = 0;
        bool answered = false, answerOk = false;
        std::string answer;
        int steps = 0, failed = 0;
        // "hpmark": this machine's player and the titan it rode then (-1 = unknown), for "unhurt".
        bool hpMarked = false;
        float hpPlayer = -1, hpTitanValue = -1;
        uint64_t hpTitan = 0;
        std::deque<std::string> injected;  // autoplay's actions
        bool subRunning = false;
        Run sub;
        uint64_t autoUntil = 0, autoStall = 0, autoCheckpoint = 0, autoEvery = 0, unblockAt = 0;
        int autoTurn = 0, autoCheckpoints = 0;
        Run both;                               // the host's half of a "both"
        Status bothStatus = Status::Running;
        std::unordered_set<uint64_t> autoSeen;  // enemies already watched before the fight
        float autoObserve = 0;                  // seconds each new group is watched (0 = none)
        int autoWindows = 0;
        std::map<std::pair<uint64_t, uint32_t>, int> waitAttempts;  // Unblock: times each (objective family, step) was asked
        float tpCentre[3]{};  // Unblock's last teleport to a volume: where the players should be once it has landed
        bool tpPending = false;
        std::map<uint64_t, int> autoJacks;  // times autoplay has tried to take each titan
        // client
        std::deque<std::pair<uint32_t, std::string>> commands;
        bool clientRunning = false;
        uint32_t clientId = 0;
        uint64_t levelLoads = 1, helloSent = 0;
        // both
        uint64_t exitAt = 0;
        uint16_t buttons = 0;
        int16_t lx = 0, ly = 0;
        uint64_t buttonsUntil = 0, stickUntil = 0;
    };

    State& S()
    {
        static State state;
        return state;
    }

    const char* ScenarioPath()
    {
        static const char* path = getenv("CRASH_MP_TEST");
        return path && *path ? path : nullptr;
    }

    void Load()
    {
        State& s = S();
        if (s.loaded)
            return;
        s.loaded = true;
        std::string path = ScenarioPath();
        std::ifstream file(path);
        if (!file)
            Log("[mp][test] can't read %s", path.c_str());
        std::string line;
        while (std::getline(file, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            size_t first = line.find_first_not_of(" \t");
            if (first != std::string::npos && line[first] != '#')
                s.script.push_back(Parse(line.substr(first)));
        }
        size_t slash = path.find_last_of("/\\"), dot = path.find_last_of('.');
        s.scenario = path.substr(slash + 1, dot == std::string::npos ? std::string::npos : dot - slash - 1);
        Log("[mp][test] begin role=%s scenario=%s", mp::net::GameRole() == mp::net::Role::Host ? "host" : "client",
            s.scenario.c_str());
    }

    void RunLuaCode(PPCContext& ctx, uint8_t* base, const std::string& code)
    {
        PPCContext call = ctx;
        dev::RunLua(call, base, code.c_str(), "mp_test");
    }

    bool OwnPosition(PPCContext& ctx, uint8_t* base, float out[3])
    {
        uint32_t own = mp::testapi::PlayerActor(mp::testapi::Slot());
        if (!own)
            return false;
        for (const Actor& a : mp::testapi::Actors(ctx, base))
            if (a.actor == own)
            {
                memcpy(out, a.pos, sizeof(a.pos));
                return true;
            }
        return false;
    }

    float Distance2(const float a[3], const float b[3])
    {
        float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
        return dx * dx + dy * dy + dz * dz;
    }

    bool Alive(const std::string& kind, const Actor& a)
    {
        return kind == "pickup" || a.hitpoints != 0.0f;
    }

    bool Ridden(uint64_t name)
    {
        for (uint32_t slot = 0; slot < mp::Players() && slot < mp::MAX_PLAYERS; ++slot)
            if (mp::testapi::Riding(slot) == name)
                return true;
        return false;
    }

    std::string Hp(float v)
    {
        char text[32];
        snprintf(text, sizeof text, "%g", double(v));
        return text;
    }

    // The director's own teleports: a mark, so tools/mp_state.py does not read them as the game jumping.
    bool Move(PPCContext& ctx, uint8_t* base, float x, float y, float z)
    {
        mp::watch::Mark("teleport");
        return mp::testapi::Teleport(ctx, base, x, y, z);
    }

    // The nearest of that kind to this machine's player, within `reach`.
    bool Nearest(PPCContext& ctx, uint8_t* base, const std::string& kind, float reach, Actor& out,
                 bool stunnedOnly = false)
    {
        float own[3];
        if (!OwnPosition(ctx, base, own))
            return false;
        float best = reach * reach;
        bool found = false;
        for (const Actor& a : mp::testapi::Actors(ctx, base))
        {
            if (!IsKind(kind, a.kind) || !Alive(kind, a) || Ridden(a.name) != (kind == "ridden") || (stunnedOnly && !mp::testapi::Stunned(a.actor)))
                continue;
            if (float d = Distance2(own, a.pos); d < best)
                best = d, out = a, found = true;
        }
        return found;
    }

    bool Exists(PPCContext& ctx, uint8_t* base, uint64_t raw)
    {
        for (const Actor& a : mp::testapi::Actors(ctx, base))
            if (a.raw == raw)
                return true;
        return false;
    }

    int Count(PPCContext& ctx, uint8_t* base, const std::string& kind)
    {
        int count = 0;
        for (const Actor& a : mp::testapi::Actors(ctx, base))
            count += IsKind(kind, a.kind) && Alive(kind, a);
        return count;
    }

    uint16_t Button(const std::string& name)
    {
        static const std::pair<const char*, uint16_t> buttons[] = {
            { "A", 0x1000 }, { "B", 0x2000 }, { "X", 0x4000 }, { "Y", 0x8000 }, { "LB", 0x0100 }, { "RB", 0x0200 },
            { "UP", 0x0001 }, { "DOWN", 0x0002 }, { "LEFT", 0x0004 }, { "RIGHT", 0x0008 }, { "START", 0x0010 },
            { "BACK", 0x0020 }, { "L3", 0x0040 }, { "R3", 0x0080 },
        };
        for (const auto& [text, mask] : buttons)
            if (name == text)
                return mask;
        return 0;
    }

    void Checkpoint(PPCContext& ctx, uint8_t* base, const std::string& name)
    {
        std::vector<Actor> actors = mp::testapi::Actors(ctx, base);
        size_t count = 0;
        for (const Actor& a : actors)
        {
            if (!a.kind)
                continue;
            count++;
            Log("[mp][test] cp %s actor name=%016llX class=%08X pos=%.2f,%.2f,%.2f hp=%.1f raw=%016llX", name.c_str(),
                (unsigned long long)a.name, a.kind, a.pos[0], a.pos[1], a.pos[2], a.hitpoints, (unsigned long long)a.raw);
        }
        for (uint32_t slot = 0; slot < mp::Players() && slot < mp::MAX_PLAYERS; ++slot)
        {
            uint32_t player = mp::testapi::PlayerActor(slot);
            for (const Actor& a : actors)
                if (player && a.actor == player)
                    Log("[mp][test] cp %s player slot=%u pos=%.2f,%.2f,%.2f hp=%.1f onfoot=%d titan=%016llX out=%d", name.c_str(),
                        slot, a.pos[0], a.pos[1], a.pos[2], a.hitpoints, mp::testapi::OnFoot(slot) ? 1 : 0,
                        (unsigned long long)mp::testapi::Riding(slot), mp::testapi::Out(slot) ? 1 : 0);
        }
        RunLuaCode(ctx, base, "local ok, v = pcall(dev.mojo) if ok then devprint('[mp][test] cp " + name +
                                  " stat mojo=' .. tostring(v)) end");
        std::string stats;
        std::vector<uint32_t> values = mp::testapi::Stats(ctx, base);
        for (size_t i = 0; i < values.size(); ++i)
            if (values[i])
                stats += " " + std::to_string(i) + "=" + std::to_string(values[i]);
        Log("[mp][test] cp %s stats%s", name.c_str(), stats.c_str());
        mp::objectives::Dump(name.c_str());
        Log("[mp][test] cp %s end actors=%zu", name.c_str(), count);
    }

    // Diagnostic after a teleport to a volume: where each player landed, and the volume's centre.
    void LogTeleport(PPCContext& ctx, uint8_t* base)
    {
        State& s = S();
        s.tpPending = false;
        std::vector<Actor> actors = mp::testapi::Actors(ctx, base);
        for (uint32_t slot = 0; slot < 2; ++slot)
        {
            uint32_t actor = mp::testapi::PlayerActor(slot);
            const Actor* found = nullptr;
            for (const Actor& a : actors)
                if (actor && a.actor == actor)
                    found = &a;
            if (found)
                Log("[mp][test] landed slot=%u pos=%.2f %.2f %.2f centre=%.2f %.2f %.2f", slot, found->pos[0],
                    found->pos[1], found->pos[2], s.tpCentre[0], s.tpCentre[1], s.tpCentre[2]);
            else
                Log("[mp][test] landed slot=%u no actor centre=%.2f %.2f %.2f", slot, s.tpCentre[0], s.tpCentre[1],
                    s.tpCentre[2]);
        }
    }

    // An action of this machine's player. words: <verb> <who> <arguments...>
    Status Act(PPCContext& ctx, uint8_t* base, Run& run)
    {
        State& s = S();
        const Command& c = run.command;
        const std::string& verb = Word(c, 0);
        uint64_t age = s.frame - run.started;
        const uint64_t prev = run.lastAge;
        run.lastAge = age;
        if (verb == "teleport")
        {
            // "all": the client's player lands beside the host's.
            float x = Number(c, 2, 0) + (Word(c, 1) == "all" && mp::testapi::Slot() ? 1.5f : 0.0f);
            return Move(ctx, base, x, Number(c, 3, 0), Number(c, 4, 0)) ? Status::Ok : Status::Failed;
        }
        if (verb == "goto" || verb == "hit" || verb == "stun")
        {
            std::string kind = verb == "stun" ? "titan" : Word(c, 2);
            Actor a;
            if (!Nearest(ctx, base, kind, verb == "hit" ? 40.0f : 1000.0f, a))
            {
                run.detail = "no " + kind;
                return age < 5 * FPS ? Status::Running : Status::Failed;
            }
            char text[48];
            snprintf(text, sizeof(text), "%016llX", (unsigned long long)a.name);
            run.detail = text;
            if (verb == "stun")
                return mp::testapi::Stun(ctx, base, a.actor) ? Status::Ok : Status::Failed;
            if (verb == "goto")
                return Move(ctx, base, a.pos[0] + 1.5f, a.pos[1] + 0.3f, a.pos[2]) ? Status::Ok
                                                                                                   : Status::Failed;
            return mp::testapi::Damage(ctx, base, a.actor, Number(c, 3, 0)) ? Status::Ok : Status::Failed;
        }
        if (verb == "use")
        {
            // "use <who> x y z": as a player uses a prop there: beside it, walk up to it pressing B, then on through
            // it (a portal takes whoever stands in it).
            float x = Number(c, 2, 0), y = Number(c, 3, 0), z = Number(c, 4, 0), own[3], lx, ly;
            if (run.phase == 0)
            {
                run.phase = 1;
                return Move(ctx, base, x + 2.0f, y + 0.5f, z) ? Status::Running : Status::Failed;
            }
            if (age > 6 * FPS || !OwnPosition(ctx, base, own))
                return Status::Ok;
            float dx = x - own[0], dz = z - own[2], d = std::sqrt(dx * dx + dz * dz);
            if (age > FPS && d > 0.4f && mp::testapi::StickTo(dx / d, dz / d, lx, ly))
                s.lx = int16_t(lx * 32767), s.ly = int16_t(ly * 32767), s.stickUntil = s.frame + PULSE;
            if (Passed(prev, age, FPS / 2) && d < 3.0f)
                s.buttons = Button("B"), s.buttonsUntil = s.frame + FPS / 10;
            run.detail = std::to_string(d);
            return Status::Running;
        }
        if (verb == "killall")
        {
            int hit = 0;
            for (const Actor& a : mp::testapi::Actors(ctx, base))
                if (IsKind(Word(c, 2).empty() ? "enemy" : Word(c, 2), a.kind) && (a.hitpoints > 0 || IsKind("titan", a.kind)))
                    hit += mp::testapi::Damage(ctx, base, a.actor, 0);
            run.detail = std::to_string(hit) + " hit";
            if (hit == 0 && Word(c, 3) == "goto")  // autoplay's wait: nothing of that kind here, go to the enemies
                S().injected.push_back("goto all enemy");
            return Status::Ok;
        }
        if (verb == "collect")
        {
            if (run.phase == 1 && !Exists(ctx, base, run.target))
                return Status::Ok;
            if (age > 6 * FPS)
                return Status::Failed;
            if (Passed(prev, age, FPS) || run.phase == 0)
            {
                Actor a;
                // Within a fight's reach: a pickup farther off may be a secret that drops whoever goes to it.
                bool found = run.phase == 0 && Nearest(ctx, base, "pickup", 30.0f, a);
                if (run.phase == 1)
                    for (const Actor& other : mp::testapi::Actors(ctx, base))
                        if (other.raw == run.target)
                            a = other, found = true;
                if (!found)
                {
                    run.detail = "no pickup";
                    return Status::Failed;
                }
                run.phase = 1;
                run.target = a.raw;
                char text[48];
                snprintf(text, sizeof(text), "%016llX", (unsigned long long)a.name);
                run.detail = text;
                Move(ctx, base, a.pos[0], a.pos[1], a.pos[2]);
            }
            return Status::Running;
        }
        if (verb == "jack")
        {
            // Next to the nearest titan and the action button until this player rides one (it must be stunned).
            if (mp::testapi::Riding(mp::testapi::Slot()))
                return Status::Ok;
            if (age > 40 * FPS)
            {
                run.detail += run.phase ? " stunned" : " never stunned here";
                return Status::Failed;
            }
            Actor a;
            if (!Nearest(ctx, base, "titan", 2000.0f, a, true) && !Nearest(ctx, base, "titan", 2000.0f, a))
            {
                run.detail = "no titan";
                return age < 5 * FPS ? Status::Running : Status::Failed;
            }
            char text[48];
            snprintf(text, sizeof(text), "%016llX", (unsigned long long)a.name);
            run.detail = text;
            bool stunned = mp::testapi::Stunned(a.actor);
            run.phase |= stunned;
            if (stunned && Word(c, 2) == "stun")
                return Status::Ok;  // left so, for the other player
            // As a player does it: next to it, facing it, X until it falls stunned, then B. From each side in turn
            // (the ground, or its turn, may leave one out of reach).
            uint64_t side = age / (3 * FPS), beat = age % (3 * FPS);
            const float reach = 2.6f, dx = side % 4 == 0 ? reach : side % 4 == 1 ? -reach : 0,
                        dz = side % 4 == 2 ? reach : side % 4 == 3 ? -reach : 0;
            float own[3];
            if (Passed(prev, age, 3 * FPS))
                Move(ctx, base, a.pos[0] + dx, a.pos[1] + 0.3f, a.pos[2] + dz);
            else if (beat > 10 && OwnPosition(ctx, base, own))
            {
                float wx = a.pos[0] - own[0], wz = a.pos[2] - own[2], gap = std::sqrt(wx * wx + wz * wz), lx, ly;
                if (gap > 0.1f && (beat < 20 || gap > 2.2f) && mp::testapi::StickTo(wx / gap, wz / gap, lx, ly))
                    s.lx = int16_t(lx * 32767), s.ly = int16_t(ly * 32767), s.stickUntil = s.frame + PULSE;
                if (Passed(prev, age, FPS / 2))
                    s.buttons = Button(stunned ? "B" : "X"), s.buttonsUntil = s.frame + FPS / 10;
            }
            return Status::Running;
        }
        if (verb == "level")
        {
            // Reloads into that level (both machines: "level all <name>").
            std::vector<std::string> levels = dev::Levels();
            auto it = std::find(levels.begin(), levels.end(), Word(c, 2));
            if (it == levels.end())
            {
                run.detail = "unknown level";
                return Status::Failed;
            }
            RunLuaCode(ctx, base, "local u = getobj(':UberManager') u:SetLevelIndex(" +
                                      std::to_string(it - levels.begin()) + ") u:ForceReload()");
            return Status::Ok;
        }
        if (verb == "press" || verb == "stick")
        {
            if (run.phase == 0)
            {
                run.phase = 1;
                if (verb == "press")
                {
                    s.buttons = Button(Word(c, 2));
                    s.buttonsUntil = s.frame + uint64_t(Number(c, 3, 0.2f) * FPS);
                    return s.buttons ? Status::Running : Status::Failed;
                }
                s.lx = int16_t(std::clamp(Number(c, 2, 0), -1.0f, 1.0f) * 32767);
                s.ly = int16_t(std::clamp(Number(c, 3, 0), -1.0f, 1.0f) * 32767);
                s.stickUntil = s.frame + uint64_t(Number(c, 4, 1.0f) * FPS);
                return Status::Running;
            }
            if (c.text.size() > 3 && c.text.ends_with(" bg"))
                return Status::Ok;  // the next command goes on while it is held
            uint64_t until = verb == "press" ? s.buttonsUntil : s.stickUntil;
            return s.frame > until + 10 ? Status::Ok : Status::Running;
        }
        if (verb == "shot")
        {
            // Screenshots of the game's picture: how many, one every so many frames.
            uint64_t count = uint64_t(Number(c, 2, 1)), every = std::max<uint64_t>(uint64_t(Number(c, 3, 1)), 1);
            if (age >= count * every)
                return Status::Ok;
            if (Passed(prev, age, every))
                input::RequestShot();
            return Status::Running;
        }
        if (verb == "fault")
        {
            mp::watch::SetFault(Word(c, 2));  // "fault client <name>": the tests of the tests
            return Status::Ok;
        }
        if (verb == "stall")
        {
            // "stall <host|client> S": this machine's game thread stops for S seconds, as a hang looks to the player.
            // Only the side named runs it (HostStep sends "stall client" to the client, refuses "stall all").
            float seconds = std::clamp(Number(c, 2, 1.0f), 0.0f, 25.0f);  // the host waits 30 s for the client's answer
            mp::watch::Mark("stall " + std::to_string(seconds));
            Log("[mp][test] stall %.1f s", seconds);
            std::this_thread::sleep_for(std::chrono::duration<float>(seconds));
            Log("[mp][test] stall over");
            return Status::Ok;
        }
        if (verb == "approach" || verb == "engage")
        {
            // Walks to the nearest enemy as a player would, on the stick, and stands by it or (engage) hits it.
            if (age > uint64_t(Number(c, 2, 5) * FPS))
            {
                s.stickUntil = 0;
                return Status::Ok;
            }
            float own[3], lx, ly;
            Actor a;
            if (!OwnPosition(ctx, base, own) || !Nearest(ctx, base, "enemy", 60.0f, a))
                return Status::Running;  // nobody left: waits its time out, the drops fly meanwhile
            float dx = a.pos[0] - own[0], dz = a.pos[2] - own[2], d = std::sqrt(dx * dx + dz * dz);
            bool fight = verb == "engage";
            if (d > (fight ? 1.5f : 4.0f) && mp::testapi::StickTo(dx / d, dz / d, lx, ly))
                s.lx = int16_t(lx * 32767), s.ly = int16_t(ly * 32767), s.stickUntil = s.frame + PULSE;
            if (Passed(prev, age, 24) && fight && d < 2.5f)
                s.buttons = Button("X"), s.buttonsUntil = s.frame + 6;
            run.detail = std::to_string(d);
            return Status::Running;
        }
        if (verb == "duel")
        {
            // "duel <who> secs [button]": walks to the other player (or the titan they ride) and hits them
            // (friendly fire).
            uint32_t other = mp::testapi::Slot() ? 0 : 1;
            if (age > uint64_t(Number(c, 2, 5) * FPS))
            {
                s.stickUntil = 0;
                return Status::Ok;
            }
            uint64_t titan = mp::testapi::Riding(other);
            uint32_t player = mp::testapi::PlayerActor(other);
            float own[3], lx, ly;
            if (!OwnPosition(ctx, base, own))
                return Status::Running;
            for (const Actor& a : mp::testapi::Actors(ctx, base))
                if (titan ? a.name == titan : a.actor == player)
                {
                    float dx = a.pos[0] - own[0], dz = a.pos[2] - own[2], d = std::sqrt(dx * dx + dz * dz);
                    if (d > 0.5f && mp::testapi::StickTo(dx / d, dz / d, lx, ly))
                        s.lx = int16_t(lx * 32767), s.ly = int16_t(ly * 32767), s.stickUntil = s.frame + (d > 2.0f ? PULSE : 2);
                    if (Passed(prev, age, 24) && d < 4.0f)
                        s.buttons = Button(Word(c, 3).empty() ? "X" : Word(c, 3)), s.buttonsUntil = s.frame + 6;
                    run.detail = std::to_string(d);
                }
            return Status::Running;
        }
        if (verb == "walk")
        {
            // "walk <who> x z secs": there on the stick, X and Y in turn on the way: a rider takes its titan along
            // (a teleport would not) and breaks what closes the path.
            float own[3], lx, ly;
            if (age > uint64_t(Number(c, 4, 10) * FPS) || !OwnPosition(ctx, base, own))
            {
                s.stickUntil = 0;
                return Status::Ok;
            }
            float dx = Number(c, 2, 0) - own[0], dz = Number(c, 3, 0) - own[2], d = std::sqrt(dx * dx + dz * dz);
            run.detail = std::to_string(d);
            if (d < 0.5f)
                return Status::Ok;
            if (mp::testapi::StickTo(dx / d, dz / d, lx, ly))
                s.lx = int16_t(lx * 32767), s.ly = int16_t(ly * 32767), s.stickUntil = s.frame + PULSE;
            if (Passed(prev, age, FPS))
                s.buttons = Button(age / FPS % 2 ? "Y" : "X"), s.buttonsUntil = s.frame + FPS / 10;
            return Status::Running;
        }
        if (verb == "continue")
        {
            // "continue [secs]": past the level's end screens as a person would, whatever their pages: A at the
            // tally (1175, a mojo room's 1182) and at the save screens after it, Y at the HUB (575, continue story)
            // or A on a host's lobby over it (CONTINUE STORY). Done back in the game (638), or at once where no end
            // screen is up.
            uint32_t node = mp::menu::Node();
            run.detail = "node " + std::to_string(node);
            if (run.phase == 0 && !mp::menu::AtLevelEnd())
                return Status::Ok;
            run.phase = 1;
            if (node == 638)
                return Status::Ok;
            if (Passed(prev, age, 3 * FPS))
                s.buttons = Button(node == 575 && !mp::menu::BlocksGameInput() ? "Y" : "A"), s.buttonsUntil = s.frame + FPS / 10;
            return age > uint64_t(Number(c, 1, 120) * FPS) ? Status::Timeout : Status::Running;
        }
        if (verb == "screen")
        {
            // "screen <who> <node> [secs]": the frontend shows that node (tools/frontend_tree.py; 638 = the game).
            uint32_t node = mp::menu::Node();
            run.detail = "node " + std::to_string(node);
            if (node == uint32_t(Number(c, 2, 0)))
                return Status::Ok;
            return age > uint64_t(Number(c, 3, 20) * FPS) ? Status::Timeout : Status::Running;
        }
        if (verb == "photo")
        {
            // The renderer saves the next frame as screenshot_<frame>.png: tools/mp_test.py pairs the two machines'.
            input::RequestShot();
            mp::watch::Mark("photo " + Word(c, 1) + " frame=" + std::to_string(input::Frame()));
            Log("[mp][test] photo %s frame=%llu", Word(c, 1).c_str(), (unsigned long long)input::Frame());
            return Status::Ok;
        }
        if (verb == "hpmark")
        {
            // "hpmark <who>": this machine's player (PlayerHitpoints: known from its controller, before any hit) and
            // the titan it rides, as they are now. "unhurt" compares with these.
            float player = mp::PlayerHitpoints(0);
            uint64_t titan = mp::testapi::Riding(mp::testapi::Slot());
            float titanHp = -1;
            for (const Actor& a : mp::testapi::Actors(ctx, base))
                if (titan && a.name == titan)
                    titanHp = a.hitpoints;
            if (player < 0 || (titan && titanHp < 0))
            {
                run.detail = "hp unknown";
                return Status::Failed;
            }
            s.hpMarked = true;
            s.hpPlayer = player;
            s.hpTitan = titan;
            s.hpTitanValue = titanHp;
            run.detail = "player " + Hp(player) + (titan ? ", titan " + Hp(titanHp) : "");
            return Status::Ok;
        }
        if (verb == "unhurt")
        {
            // "unhurt <who>": fails if this machine's player, or the titan it rode at "hpmark", lost hitpoints, or
            // that titan is gone or no longer ridden. Unknown hitpoints now count as a failure.
            if (!s.hpMarked)
            {
                run.detail = "no hpmark";
                return Status::Failed;
            }
            float player = mp::PlayerHitpoints(0);
            if (player < 0)
            {
                run.detail = "hp unknown";
                return Status::Failed;
            }
            bool lost = player < s.hpPlayer - 0.01f;
            run.detail = "player " + Hp(s.hpPlayer) + " -> " + Hp(player);
            if (s.hpTitan)
            {
                bool exists = false;
                float now = -1;
                for (const Actor& a : mp::testapi::Actors(ctx, base))
                    if (a.name == s.hpTitan)
                        exists = true, now = a.hitpoints;
                bool ridden = Ridden(s.hpTitan);
                lost = lost || !exists || !ridden || now < 0 || now < s.hpTitanValue - 0.01f;
                run.detail += ", titan " + Hp(s.hpTitanValue) + " -> " +
                              (!exists ? "gone" : !ridden ? "not ridden" : now < 0 ? "hp unknown" : Hp(now));
            }
            return lost ? Status::Failed : Status::Ok;
        }
        if (verb == "lua")
        {
            RunLuaCode(ctx, base, Rest(c.text, 2));
            return Status::Ok;
        }
        run.detail = "unknown command";
        return Status::Failed;
    }

    bool IsAction(const std::string& verb)
    {
        for (const char* v : { "approach", "engage", "duel", "walk", "fault", "teleport", "goto", "hit", "stun", "jack", "level", "killall", "collect", "press", "stick",
                               "use", "lua", "shot", "stall", "screen", "continue", "hpmark", "unhurt" })
            if (verb == v)
                return true;
        return false;
    }

    void SendCommand(uint32_t id, const std::string& text)
    {
        std::vector<uint8_t> message{ uint8_t(id >> 24), uint8_t(id >> 16), uint8_t(id >> 8), uint8_t(id) };
        message.insert(message.end(), text.begin(), text.begin() + std::min<size_t>(text.size(), 800));
        mp::net::SendEvent(1, mp::test::EVENT_COMMAND, message.data(), message.size());
    }

    // Sends the host's current command to the client and waits for its answer.
    Status Remote(Run& run, const std::string& text)
    {
        State& s = S();
        if (!run.id)
        {
            run.id = s.awaiting = ++s.commandId;
            s.answered = false;
            SendCommand(run.id, text);
            return Status::Running;
        }
        if (s.answered)
        {
            run.detail = s.answer;
            return s.answerOk ? Status::Ok : Status::Failed;
        }
        return Status::Running;
    }

    bool Compare(int value, const std::string& op, int wanted)
    {
        return op == ">=" ? value >= wanted : op == "<=" ? value <= wanted : value == wanted;
    }

    // What a blocked story wants: first what a player would do, the second time it is taken as done.
    void Unblock(PPCContext& ctx, uint8_t* base, const char* who)
    {
        State& s = S();
        if (s.tpPending)  // where the last teleport to a volume left both players, now that both have applied it
            LogTeleport(ctx, base);
        mp::objectives::StoryWait wait;
        float own[3];
        bool placed = OwnPosition(ctx, base, own);
        if (!mp::objectives::NextWait(ctx, base, placed ? own : nullptr, wait))
        {
            s.injected.push_back(std::string("goto ") + who + " enemy");
            return;
        }
        Log("[mp][test] wait id=%016llX step=%u check=%08X try=%u", (unsigned long long)wait.objective, wait.step,
            wait.check, wait.tries);
        // The director's own count: waits take turns and a looping objective resets wait.tries, so neither shows
        // that a step has not moved.
        // Keyed by the objective's family (its id without the last two bytes): the repeated volumes of one level
        // differ only there, and each would otherwise count on its own and never reach 3.
        std::pair<uint64_t, uint32_t> family{ wait.objective >> 16, wait.step };
        int attempt = ++s.waitAttempts[family];
        if (attempt >= 3)
        {
            Log("[mp][test] forced objective=%016llX step=%u check=%08X after=%d", (unsigned long long)wait.objective,
                wait.step, wait.check, attempt);
            mp::objectives::Force(wait.objective);
            s.waitAttempts.erase(family);
            return;
        }
        if (wait.check == 0x82217128 || wait.check == 0x82219908)
            Log("[mp][test] wait at %.2f %.2f %.2f placed=%d", wait.pos[0], wait.pos[1], wait.pos[2], wait.hasPosition);
        if (wait.tries == 0 && wait.hasPosition && wait.check == 0x82217128)  // interaction
        {
            char text[96];
            snprintf(text, sizeof(text), "use %s %.2f %.2f %.2f", who, wait.pos[0], wait.pos[1], wait.pos[2]);
            s.injected.push_back(text);
            s.injected.push_back("press all A");  // a tutorial stone opens a box that holds both players until closed
        }
        else if (wait.tries == 0 && wait.hasPosition && mp::testapi::Riding(mp::testapi::Slot()) &&
                 OwnPosition(ctx, base, own) && Distance2(own, wait.pos) < 45.0f * 45.0f)
        {
            // On a titan, near: walk there (a gate it breaks is on the way). Further, the teleport below does not move a
            // mounted player (the titan stays and holds it): walls stop a straight walk. The other player stays: put on the same spot it would stand inside the titan.
            char text[96];
            snprintf(text, sizeof(text), "walk host %.2f %.2f 10", wait.pos[0], wait.pos[2]);
            s.injected.push_back(text);
        }
        else if (wait.tries == 0 && wait.hasPosition)
        {
            char text[96];
            snprintf(text, sizeof(text), "teleport all %.2f %.2f %.2f", wait.pos[0], wait.pos[1] + 0.5f, wait.pos[2]);
            s.injected.push_back(text);
            memcpy(s.tpCentre, wait.pos, sizeof(wait.pos));
            s.tpPending = true;
        }
        else if (wait.tries == 0 && (wait.check == 0x82217480 || wait.check == 0x822175E0))  // jack, jacking
        {
            s.injected.push_back("stun host");
            s.injected.push_back(std::string("jack ") + who);
        }
        else if (wait.tries == 0 && (wait.check == 0x82217BD8 || wait.check == 0x82217D00 ||
                                     wait.check == 0x82219E98 || wait.check == 0x8221A108))
            // group, enemies alive; and / not: no volume under them (NextWait takes that one), so the enemies they watch
            s.injected.push_back("killall host fodder goto");
        // else: nothing this time; the third attempt on the same wait forces it (above)
    }

    // Autoplay: the players fight what is near, take what lies around, and when nothing in the level has moved for
    // a while the next story wait is satisfied for them. Each action is a command of its own, in turns.
    void Autoplay(PPCContext& ctx, uint8_t* base)
    {
        State& s = S();
        if (s.frame >= s.autoCheckpoint)
        {
            s.autoCheckpoint = s.frame + s.autoEvery;
            s.injected.push_back("checkpoint auto" + std::to_string(++s.autoCheckpoints));
            return;
        }
        // With no client (a "# solo: yes" scenario) every turn is the host's.
        const char* who = (s.autoTurn++ & 1) && s.clientHello ? "client" : "host";
        Actor a;
        // A group nobody has met: both players go to it and watch it before anybody hits, then fight it by hand.
        if (s.autoObserve > 0 && s.autoWindows < 8 && Nearest(ctx, base, "enemy", 40.0f, a) && !s.autoSeen.count(a.raw))
        {
            for (const Actor& other : mp::testapi::Actors(ctx, base))
                if (IsKind("enemy", other.kind) && Distance2(other.pos, a.pos) < 25.0f * 25.0f)
                    s.autoSeen.insert(other.raw);
            std::string n = std::to_string(++s.autoWindows), time = std::to_string(s.autoObserve);
            s.injected.push_back("goto all enemy");
            s.injected.push_back("approach all 2");
            s.injected.push_back("observe " + time + " auto" + n);
            s.injected.push_back("engage all 6");
            return;
        }
        // A titan to take while on foot: a person rides it (some paths open only to one).
        if (!mp::testapi::Riding(mp::testapi::Slot()) && s.autoTurn % 3 == 0 && Nearest(ctx, base, "titan", 40.0f, a) &&
            ++s.autoJacks[a.raw] <= 2)  // a few tries: one out of reach must not take every turn
            s.injected.push_back("jack host");
        // On a titan, another one near (a group to beat): walk into it attacking.
        else if (mp::testapi::Riding(mp::testapi::Slot()) && s.autoTurn % 2 == 0 &&
                 Nearest(ctx, base, "titan", 40.0f, a))
        {
            char text[96];
            snprintf(text, sizeof(text), "walk host %.2f %.2f 4", a.pos[0], a.pos[2]);
            s.injected.push_back(text);
        }
        // Titans are not hit: "hit" takes all their hitpoints, and one left at 0 can be neither jacked nor beaten.
        else if (Nearest(ctx, base, "fodder", 40.0f, a) && a.hitpoints > 0 && s.autoTurn % 4 != 0)
            s.injected.push_back(std::string("hit ") + who + " fodder");
        else if (Nearest(ctx, base, "boss", 40.0f, a) && a.hitpoints > 0 && s.autoTurn % 4 != 0)
            s.injected.push_back(std::string("hit ") + who + " boss");
        else if (Nearest(ctx, base, "pickup", 30.0f, a) && s.autoTurn % 3 == 0)
            s.injected.push_back(std::string("collect ") + who);
        else if (s.frame >= s.unblockAt)
        {
            // Also while steps run: a level's watchers loop all the time.
            s.unblockAt = s.frame + s.autoStall;
            Unblock(ctx, base, who);
        }
        else
            s.injected.push_back("sleep 1");
    }

    const char* Name(Status status)
    {
        return status == Status::Ok ? "ok" : status == Status::Timeout ? "timeout" : "failed";
    }

    Status HostStep(PPCContext& ctx, uint8_t* base, Run& run)
    {
        State& s = S();
        const Command& c = run.command;
        const std::string& verb = Word(c, 0);
        uint64_t age = s.frame - run.started;
        if (verb == "sleep")
            return age >= uint64_t(Number(c, 1, 1) * FPS) ? Status::Ok : Status::Running;
        if (verb == "together")
        {
            mp::watch::Mark("together");  // the players have to be side by side now (tools/mp_state.py, zone)
            return Status::Ok;
        }
        if (verb == "both")
        {
            // "both <host's action> || <client's action>": at the same time, until both are done.
            size_t cut = c.text.find(" || ");
            if (cut == std::string::npos)
                return Status::Failed;
            if (run.phase == 0)
            {
                run.phase = 1;
                s.both = { Parse(c.text.substr(5, cut - 5)), s.frame };
                s.bothStatus = Status::Running;
            }
            if (s.bothStatus == Status::Running)
                s.bothStatus = Act(ctx, base, s.both);
            Status there = Remote(run, c.text.substr(cut + 4));
            run.detail = "host: " + s.both.detail + ", client: " + s.answer;
            if (s.bothStatus == Status::Running || there == Status::Running)
                return Status::Running;
            return s.bothStatus == Status::Ok && there == Status::Ok ? Status::Ok : Status::Failed;
        }
        if (verb == "photo")
        {
            SendCommand(++s.commandId, c.text);  // its answer is not waited for: the two frames have to be close
            return Act(ctx, base, run);
        }
        if (verb == "observe")
        {
            // Time for the watch (mp_watch.cpp) with nobody teleporting nor killing; three pairs of pictures.
            uint64_t whole = uint64_t(Number(c, 1, 8) * FPS);
            for (int i = 1; i <= 3; ++i)
                if (run.phase < i && age >= whole * i / 4)
                {
                    run.phase = i;
                    std::string name = Word(c, 2).empty() ? "observe" + std::to_string(s.steps) : Word(c, 2);
                    Run shot{ Parse("photo " + name + "_" + std::to_string(i)), s.frame };
                    SendCommand(++s.commandId, shot.command.text);
                    Act(ctx, base, shot);
                }
            return age >= whole ? Status::Ok : Status::Running;
        }
        if (verb == "wait")
        {
            float timeout = 30;
            for (size_t i = 1; i + 1 < c.words.size(); ++i)
                if (c.words[i] == "timeout")
                    timeout = Number(c, i + 1, 30);
            bool done = false;
            if (Word(c, 1) == "level")
                done = mp::InLevel();
            else if (Word(c, 1) == "client")
                done = s.clientHello && s.frame - s.helloAt > 5 * FPS;  // the game has placed its player
            else if (Word(c, 1) == "objective")
            {
                // "wait objective <name hash> >= <steps run>"
                int value = mp::objectives::StepsOf(strtoull(Word(c, 2).c_str(), nullptr, 16));
                run.detail = "step " + std::to_string(value);
                done = value >= 0 && Compare(value, Word(c, 3), int(Number(c, 4, 0)));
            }
            else
            {
                int value = Count(ctx, base, Word(c, 1));
                run.detail = "count " + std::to_string(value);
                done = Compare(value, Word(c, 2), int(Number(c, 3, 0)));
            }
            return done ? Status::Ok : age > uint64_t(timeout * FPS) ? Status::Timeout : Status::Running;
        }
        if (verb == "checkpoint")
        {
            if (run.phase == 0)
            {
                if (age < SETTLE)
                    return Status::Running;
                run.phase = 1;
                Status sent = s.clientHello ? Remote(run, c.text) : Status::Ok;
                Checkpoint(ctx, base, Word(c, 1));
                return sent;
            }
            return s.clientHello ? Remote(run, c.text) : Status::Ok;
        }
        if (verb == "force")
        {
            mp::objectives::StoryWait wait;
            float own[3];
            bool placed = OwnPosition(ctx, base, own);
            if (!mp::objectives::NextWait(ctx, base, placed ? own : nullptr, wait))
                return Status::Failed;
            mp::objectives::Force(wait.objective);
            return Status::Ok;
        }
        if (verb == "autoplay")
        {
            if (run.phase == 0)
            {
                run.phase = 1;
                s.autoUntil = s.frame + uint64_t(Number(c, 1, 60) * FPS);
                s.autoStall = uint64_t(Number(c, 2, 8) * FPS);
                s.autoEvery = uint64_t(Number(c, 3, 20) * FPS);
                s.autoObserve = Number(c, 4, 0);
                s.autoSeen.clear();
                s.autoWindows = 0;
                s.autoCheckpoint = s.frame + s.autoEvery;
                s.unblockAt = s.frame + s.autoStall;
            }
            if (!s.subRunning)
            {
                // The level's end screen ends it too: its actions would work that screen.
                if (s.frame >= s.autoUntil || mp::menu::AtLevelEnd())
                    return Status::Ok;
                if (s.injected.empty())
                    Autoplay(ctx, base);
                if (s.injected.empty())
                    return Status::Running;
                s.sub = { Parse(s.injected.front()), s.frame };
                s.injected.pop_front();
                s.subRunning = true;
                mp::watch::Mark("begin auto \"" + s.sub.command.text + "\"");
            }
            Status status = HostStep(ctx, base, s.sub);
            if (status == Status::Running && s.sub.id && s.frame - s.sub.started > 30 * FPS)
                status = Status::Timeout;
            if (status != Status::Running)
            {
                s.subRunning = false;
                mp::watch::Mark("end auto \"" + s.sub.command.text + "\" " + Name(status));
                Log("[mp][test] auto \"%s\" %s %s", s.sub.command.text.c_str(), Name(status), s.sub.detail.c_str());
            }
            return Status::Running;
        }
        if (verb == "stall" && Word(c, 1) != "host" && Word(c, 1) != "client")
        {
            run.detail = "stall needs host or client";  // one side at a time: a freeze of both is "wait" plus a level
            return Status::Failed;
        }
        if (IsAction(verb))
        {
            if (verb == "level" && run.phase == 0 && !run.id)
                s.clientHello = false;  // "wait client" again once it is in the new level
            const std::string& who = Word(c, 1);
            // Both players somewhere else: the host's first, or the game pulls the client's back to where it still is.
            if (verb == "teleport" && who == "all")
            {
                if (run.phase == 0)
                {
                    run.phase = 1;
                    run.started = s.frame;
                    return Act(ctx, base, run) == Status::Ok ? Status::Running : Status::Failed;
                }
                if (s.frame - run.started < FPS)
                    return Status::Running;
                return s.clientHello ? Remote(run, c.text) : Status::Ok;
            }
            if (who == "client")
                return Remote(run, c.text);
            if (who == "all" && s.clientHello && !run.id)
                Remote(run, c.text);
            Status mine = run.phase == 2 ? Status::Ok : Act(ctx, base, run);
            if (who != "all" || mine != Status::Ok || !s.clientHello)
                return mine;
            run.phase = 2;
            return Remote(run, c.text);
        }
        run.detail = "unknown command";
        return Status::Failed;
    }

    void Finish()
    {
        State& s = S();
        Log("[mp][test] done steps=%d failed=%d", s.steps, s.failed);
        s.exitAt = s.frame + EXIT_AFTER;
    }

    void HostTick(PPCContext& ctx, uint8_t* base)
    {
        State& s = S();
        if (s.exitAt)
            return;
        // A scenario that starts with "wait client" starts with the client; any other plays alone first.
        if (!s.clientHello && !s.steps && s.next == 0 && !s.running && !s.script.empty() &&
            Word(s.script[0], 0) == "wait" && Word(s.script[0], 1) == "client")
        {
            if (s.frame > 90 * FPS)
            {
                Log("[mp][test] step 0 \"wait client\" timeout");
                s.failed++;
                Finish();
            }
            return;
        }
        if (!s.running)
        {
            if (s.next >= s.script.size())
            {
                SendCommand(++s.commandId, "done");
                Finish();
                return;
            }
            s.run = { s.script[s.next++], s.frame };
            s.running = true;
            mp::watch::Mark("begin \"" + s.run.command.text + "\"");
        }
        Status status = HostStep(ctx, base, s.run);
        // A client that does not answer.
        if (status == Status::Running && s.run.id && s.frame - s.run.started > 30 * FPS)
            status = Status::Timeout;
        if (status == Status::Running)
            return;
        s.running = false;
        s.steps++;
        s.failed += status != Status::Ok;
        mp::watch::Mark("end \"" + s.run.command.text + "\" " + Name(status));
        Log("[mp][test] step %d \"%s\" %s %s", s.steps, s.run.command.text.c_str(), Name(status), s.run.detail.c_str());
    }

    void ClientTick(PPCContext& ctx, uint8_t* base)
    {
        State& s = S();
        if (s.helloSent != s.levelLoads && mp::InLevel())
        {
            s.helloSent = s.levelLoads;
            mp::net::SendEvent(0, mp::test::EVENT_HELLO, nullptr, 0);
        }
        if (s.exitAt)
            return;
        if (!s.clientRunning)
        {
            if (s.commands.empty())
                return;
            s.clientId = s.commands.front().first;
            s.run = { Parse(s.commands.front().second), s.frame };
            s.commands.pop_front();
            s.clientRunning = true;
        }
        const std::string& verb = Word(s.run.command, 0);
        if (verb == "done")
        {
            Finish();
            return;
        }
        Status status;
        if (verb == "checkpoint")
        {
            if (s.frame - s.run.started < FPS / 2)
                return;
            Checkpoint(ctx, base, Word(s.run.command, 1));
            status = Status::Ok;
        }
        else
            status = Act(ctx, base, s.run);
        if (status == Status::Running)
            return;
        s.clientRunning = false;
        mp::watch::Mark("end client \"" + s.run.command.text + "\" " + Name(status));
        std::vector<uint8_t> message{ uint8_t(s.clientId >> 24), uint8_t(s.clientId >> 16), uint8_t(s.clientId >> 8),
                                      uint8_t(s.clientId), uint8_t(status == Status::Ok) };
        message.insert(message.end(), s.run.detail.begin(), s.run.detail.end());
        mp::net::SendEvent(0, mp::test::EVENT_RESULT, message.data(), message.size());
        Log("[mp][test] client \"%s\" %s %s", s.run.command.text.c_str(), status == Status::Ok ? "ok" : "failed",
            s.run.detail.c_str());
    }
}

namespace mp::test
{
    bool Active() { return ScenarioPath() != nullptr; }

    void LevelLoaded() { S().levelLoads++; }

    void Tick(PPCContext& ctx, uint8_t* base)
    {
        if (!Active() || mp::net::GameRole() == mp::net::Role::None)
            return;
        State& s = S();
        const uint64_t now = mp::GameMs();
        if (!s.zeroMs)
            s.zeroMs = now;
        s.frame = (now - s.zeroMs) * FPS / 1000;  // virtual ticks from the first one, whatever the frame rate
        if (s.exitAt && s.frame >= s.exitAt)
        {
            // The run is over: the log is what matters, not a shutdown.
            fflush(nullptr);
            std::_Exit(2);
        }
        if (!s.loaded && !mp::InLevel())
            return;
        Load();
        if (mp::net::GameRole() == mp::net::Role::Host)
            HostTick(ctx, base);
        else
            ClientTick(ctx, base);
    }

    void OnEvent(uint32_t fromSlot, uint8_t type, const uint8_t* data, size_t size)
    {
        if (!Active())
            return;
        State& s = S();
        if (type == EVENT_HELLO && fromSlot > 0)
            s.clientHello = true, s.helloAt = s.frame;
        else if (type == EVENT_COMMAND && fromSlot == 0 && size >= 4)
        {
            uint32_t id = uint32_t(data[0]) << 24 | uint32_t(data[1]) << 16 | uint32_t(data[2]) << 8 | data[3];
            s.commands.emplace_back(id, std::string(reinterpret_cast<const char*>(data) + 4, size - 4));
        }
        else if (type == EVENT_RESULT && size >= 5)
        {
            uint32_t id = uint32_t(data[0]) << 24 | uint32_t(data[1]) << 16 | uint32_t(data[2]) << 8 | data[3];
            if (id != s.awaiting)
                return;
            s.answered = true;
            s.answerOk = data[4] != 0;
            s.answer.assign(reinterpret_cast<const char*>(data) + 5, size - 5);
        }
    }

    uint16_t MenuPad()
    {
        if (!Active())
            return 0;
        State& s = S();
        return s.frame < s.buttonsUntil ? s.buttons : 0;
    }

    void Pad(XINPUT_GAMEPAD& pad)
    {
        if (!Active())
            return;
        State& s = S();
        // With one of the runtime's screens open (the lobby over the HUB) the game gets no press: it is the screen's.
        if (!mp::menu::BlocksGameInput())
            pad.wButtons |= MenuPad();
        if (s.frame < s.stickUntil)
            pad.sThumbLX = s.lx, pad.sThumbLY = s.ly;
    }
}

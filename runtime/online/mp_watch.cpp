#include "mp_watch.h"
#include "mp_menu.h"

#include "mp.h"
#include "mp_test.h"
#include "../diagnostics.h"
#include "../kernel/memory.h"
#include "../kernel/input.h"
#include "../settings/skip_cinematics.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
    // Behaviours, by vtable (private/symbols/rtti.json), found among the pointers of the actor's behaviour controller
    // (actor +0x1C). Their actor is at +28 (physics: +96; a fight tree's +28 is its context, whose +16 is the actor).
    constexpr uint32_t DAMAGEABLE = 0x8201145C, PHYSICS = 0x8201563C, JACKING = 0x820123B4, CHARACTER_RENDER = 0x82015BC4,
                       RENDER = 0x8201609C, STATE_PROP = 0x8201641C, ATTACHABLE = 0x8200FCFC, CHARACTER_TREE = 0x82010474,
                       TREE = 0x82011B14, ACTOR = 0x820007A4;
    constexpr uint32_t RENDER_REACH = 0x100;
    constexpr uint32_t ACCESSORY = 0x8201662C, FODDER = 0x82017D5C, CRASH = 0x82016BD4, COLLECTABLE = 0x82016A6C;
    constexpr uint64_t STILL_MS = 100, KEEP_MS = 5000, RESCAN_MS = 2000;
    constexpr float NEAR_PLAYER = 60.0f;  // of a player: characters further than this are written like props

    bool Pointer(uint32_t p) { return (p >= 0x40000000 && p < 0x7F000000) || (p >= 0xA0000000 && p < 0xC0000000); }
    float F(uint32_t at)
    {
        uint32_t bits = LoadBE32(at);
        float f;
        memcpy(&f, &bits, 4);
        return f;
    }
    void StoreF(uint32_t at, float f)
    {
        uint32_t bits;
        memcpy(&bits, &f, 4);
        StoreBE32(at, bits);
    }
    uint8_t Byte(uint32_t at) { return *g_memory.Translate(at); }

    struct Links
    {
        uint32_t controller = 0, damageable = 0, physics = 0, jacking = 0, render = 0, prop = 0, attachable = 0, context = 0;
        uint64_t scanned = 0;
        std::string name;  // before a jack renames it
    };

    struct Row
    {
        uint32_t kind = 0, tree = 0, node = 0, mode = 0, flags = 0;
        int state = -1;
        float pos[3]{}, body[3]{}, yaw = 0, time = -1, hp = -1, stun = -1;
        std::string parent = "-", target = "-";
    };

    struct Last
    {
        Row row;
        uint64_t written = 0, seen = 0;
    };

    struct State
    {
        FILE* file = nullptr;
        bool tried = false;
        std::unordered_map<uint32_t, Links> links;     // by actor
        std::unordered_map<std::string, Last> last;
        std::string world;
        uint64_t worldAt = 0, frame = 0;
        // faults
        struct Moved { float was[12], put[12]; };
        std::unordered_map<uint32_t, Moved> moved;     // by transform
        std::unordered_map<std::string, std::vector<float>> held;
        std::unordered_map<std::string, std::pair<float, uint64_t>> hp;
    };
    State& S()
    {
        static State s;
        return s;
    }

    std::string& Fault()
    {
        static std::string fault;
        return fault;
    }

    FILE* File()
    {
        State& s = S();
        if (!s.tried)
        {
            s.tried = true;
            const char* folder = getenv("CRASH_SCREENSHOT_DIR");
            const char* role = mp::net::GameRole() == mp::net::Role::Host ? "host" : "client";
            std::filesystem::path path = std::filesystem::path(folder && *folder ? folder : ".") / (std::string("state_") + role + ".tsv");
            s.file = fopen(path.string().c_str(), "w");
            if (s.file)
            {
                setvbuf(s.file, nullptr, _IOFBF, 1 << 20);
                // This clock's reading and the wall clock's at one instant: Wine's steady clock is not Linux's, so
                // tools/mp_state.py needs the pair to put a Windows and a Linux side on one timebase.
                const uint64_t clock = mp::NowMs();
                const uint64_t wall = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count();
                fprintf(s.file, "# v1 role=%s slot=%u clock=%llu unix=%llu\n", role, mp::testapi::Slot(),
                        (unsigned long long)clock, (unsigned long long)wall);
            }
            Log("[mp][watch] %s %s", s.file ? "writing" : "can't write", path.string().c_str());
        }
        return s.file;
    }

    void Scan(uint32_t actor, Links& l, uint64_t now)
    {
        uint32_t controller = LoadBE32(actor + 0x1C);
        std::string name = l.name;
        l = {};
        l.name = name;
        l.controller = controller;
        l.scanned = now;
        // A character (enemy, titan, player) keeps its render behaviour in the actor itself (+340).
        if (uint32_t b = LoadBE32(actor + 340); Pointer(b) && !(b & 3) && LoadBE32(b) == CHARACTER_RENDER)
            l.render = b;
        for (uint32_t o = 0; Pointer(controller) && o < 0x400; o += 4)
        {
            uint32_t b = LoadBE32(controller + o);
            if (!Pointer(b) || (b & 3))
                continue;
            switch (LoadBE32(b))
            {
            case DAMAGEABLE: if (LoadBE32(b + 28) == actor && Pointer(LoadBE32(b + 64))) l.damageable = b; break;
            case PHYSICS: if (LoadBE32(b + 96) == actor) l.physics = b; break;
            case JACKING: if (LoadBE32(b + 28) == actor) l.jacking = b; break;
            // A render behaviour does not point back at its actor: the first one near the start of the controller is
            // its own (further on the scan runs into the next object).
            case CHARACTER_RENDER: case RENDER: if (!l.render && o < RENDER_REACH) l.render = b; break;
            case STATE_PROP: if (!l.prop && o < RENDER_REACH) l.prop = b, l.render = l.render ? l.render : b; break;
            case ATTACHABLE: if (LoadBE32(b + 28) == actor) l.attachable = b; break;
            case CHARACTER_TREE: case TREE:
                if (uint32_t c = LoadBE32(b + 28); Pointer(c) && LoadBE32(c + 16) == actor)
                    l.context = c;
                break;
            }
        }
    }

    // A behaviour can go, or its actor's memory become another's: what was found is checked before each use.
    Links& LinksOf(uint32_t actor, uint64_t now)
    {
        Links& l = S().links[actor];
        auto stale = [&](uint32_t b, uint32_t at) { return b && LoadBE32(b + at) != actor; };
        if (!l.scanned || l.controller != LoadBE32(actor + 0x1C) || now - l.scanned > RESCAN_MS || stale(l.damageable, 28) ||
            stale(l.physics, 96) || stale(l.jacking, 28) || stale(l.attachable, 28) ||
            stale(l.context, 16))
            Scan(actor, l, now);
        return l;
    }

    // The tree a node is in: its ancestor right under the trees' root (as in mp_actions.cpp).
    uint32_t TreeOf(uint32_t node)
    {
        for (int depth = 0; Pointer(node) && depth < 64; ++depth)
        {
            uint32_t parent = LoadBE32(node + 16);
            if (!Pointer(parent))
                return 0;
            if (!Pointer(LoadBE32(parent + 16)))
                return node;
            node = parent;
        }
        return 0;
    }

    bool Character(uint32_t kind)
    {
        switch (kind)
        {
        case 0x82017B04: case 0x82017B8C: case FODDER: case 0x82017E5C: case 0x82017F0C: case 0x82017CDC: case 0x82017C5C: case 0x82017DDC:
        case ACCESSORY: case CRASH:
            return true;
        }
        return false;
    }

    // An actor's name for both machines. The players have each machine's own numbering: P<slot> instead. A titan is
    // renamed while it is ridden: the name it had before stands.
    std::string NameFor(uint32_t actor, uint64_t name, Links& l, bool ridden)
    {
        for (uint32_t slot = 0; slot < mp::Players() && slot < mp::MAX_PLAYERS; ++slot)
            if (mp::testapi::PlayerActor(slot) == actor)
                return "P" + std::to_string(slot);
        if (l.name.empty() || !ridden)
        {
            char text[24];
            snprintf(text, sizeof(text), "%016llX", (unsigned long long)name);
            l.name = text;
        }
        return l.name;
    }

    // The titan that player rides (its jacking behaviour's +36 points at the pointer to it).
    uint32_t MountOf(const Links& l)
    {
        uint32_t cell = l.jacking ? LoadBE32(l.jacking + 36) : 0, titan = Pointer(cell) ? LoadBE32(cell) : 0;
        return Pointer(titan) && LoadBE32(titan) == ACTOR ? titan : 0;
    }

    uint32_t ParentOf(const Links& l)
    {
        uint32_t p = l.attachable ? LoadBE32(l.attachable + 44) : 0;
        if (!Pointer(p))
            return 0;
        if (LoadBE32(p) == ACTOR)
            return p;
        uint32_t actor = LoadBE32(p + 28);  // a behaviour: its actor
        return Pointer(actor) && LoadBE32(actor) == ACTOR ? actor : 0;
    }

    bool Same(const Row& a, const Row& b)
    {
        for (int i = 0; i < 3; ++i)
            if (std::abs(a.pos[i] - b.pos[i]) > 0.002f || std::abs(a.body[i] - b.body[i]) > 0.02f)
                return false;
        return std::abs(a.yaw - b.yaw) < 0.5f && a.kind == b.kind && a.tree == b.tree && a.node == b.node && a.hp == b.hp &&
               a.flags == b.flags && a.state == b.state && a.parent == b.parent && a.target == b.target &&
               std::abs(a.stun - b.stun) < 0.02f &&
               // A Crash's animation time too: while it stands still in both files, the world is stopped there.
               (a.kind != CRASH || a.time == b.time);
    }

    void Write(const std::string& name, const Row& r, uint64_t now)
    {
        fprintf(S().file, "A %llu %s %08X %s %.3f %.3f %.3f %.3f %.3f %.3f %.1f %08X %u %.2f %u %.2f %.2f %u %s %d\n",
                (unsigned long long)now, name.c_str(), r.kind, r.parent.c_str(), r.pos[0], r.pos[1], r.pos[2], r.body[0],
                r.body[1], r.body[2], r.yaw, r.tree, r.node, r.time, r.mode, r.hp, r.stun, r.flags, r.target.c_str(), r.state);
    }

    // Moves the picture only: Begin puts back what the frame had.
    void Put(uint32_t xf, const float to[12])
    {
        State::Moved m;
        for (int i = 0; i < 12; ++i)
        {
            uint32_t at = xf + i / 3 * 16 + i % 3 * 4;
            m.was[i] = F(at);
            m.put[i] = to[i];
            StoreF(at, to[i]);
        }
        S().moved[xf] = m;
    }

    void Spoil(const std::string& fault, uint32_t xf, uint32_t kind, const std::string& name, uint32_t mount)
    {
        float m[12];
        for (int i = 0; i < 12; ++i)
            m[i] = F(xf + i / 3 * 16 + i % 3 * 4);
        uint64_t frame = S().frame;
        bool enemy = Character(kind) && kind != CRASH && kind != ACCESSORY;
        if (fault == "lift" && enemy)
            m[10] += 1.5f;
        else if (fault == "twitch" && enemy)
            m[9] += frame / 6 % 2 ? 0.5f : 0.0f;
        else if (fault == "turn" && enemy)
            for (int i : { 0, 1, 2, 6, 7, 8 })
                m[i] = -m[i];
        else if (fault == "freeze" && kind == FODDER)
        {
            std::vector<float>& held = S().held[name];
            if (held.empty())
                held.assign(m, m + 12);
            std::copy(held.begin(), held.end(), m);
        }
        else if (fault == "glasses" && kind == ACCESSORY)
            m[9] += 1.0f;
        else if (fault == "seat" && mount && Pointer(LoadBE32(mount + 44)))
        {
            uint32_t t = LoadBE32(mount + 44);
            for (int i = 0; i < 3; ++i)
                m[9 + i] = F(t + 48 + i * 4) - 1.5f * F(t + 32 + i * 4);  // on the floor behind the titan
        }
        else
            return;
        Put(xf, m);
    }

    void World(PPCContext& ctx, uint8_t* base, uint64_t now)
    {
        State& s = S();
        if (now - s.worldAt < 250)
            return;
        std::vector<uint32_t> stats = mp::testapi::Stats(ctx, base);
        std::string text;
        for (size_t i = 0; i < stats.size(); ++i)
            if (stats[i])
                text += (text.empty() ? "" : ",") + std::to_string(i) + ":" + std::to_string(stats[i]);
        uint32_t sm = mp::StreamManager(), room = sm ? LoadBE32(sm + 636) : 0;
        std::string label = room ? mp::RoomLabel(room) : "-";
        std::replace(label.begin(), label.end(), ' ', '_');
        // A level's end screens count as a cutscene: each machine leaves them and loads the next level in its own time.
        bool held = cutscenes::CutscenePlaying() || mp::menu::AtLevelEnd();
        std::string head = (label.empty() ? "-" : label) + (held ? " 1" : " 0");
        if (head + text == s.world && now - s.worldAt < 1000)
            return;
        s.world = head + text;
        s.worldAt = now;
        fprintf(s.file, "W %llu %s %llu %s\n", (unsigned long long)now, head.c_str(), (unsigned long long)input::Frame(),
                text.empty() ? "-" : text.c_str());
    }
}

namespace mp::watch
{
    bool Active()
    {
        static const bool on = [] {
            const char* e = getenv("CRASH_MP_WATCH");
            return e ? atoi(e) != 0 : mp::test::Active();  // 0: a test run without it, to rule it out
        }();
        return on && mp::Enabled() && mp::net::GameRole() != mp::net::Role::None;
    }

    void Mark(const std::string& text)
    {
        if (Active() && File())
            fprintf(S().file, "M %llu %s\n", (unsigned long long)NowMs(), text.c_str());
    }

    void SetFault(const std::string& name)
    {
        Fault() = name;
        S().held.clear();
        S().hp.clear();
    }

    void Hit(uint32_t victim, uint32_t attacker, float delta, bool applied)
    {
        if (!Active() || !File() || delta == 0)
            return;
        auto name = [](uint32_t actor) -> std::string {
            for (uint32_t slot = 0; slot < Players() && slot < MAX_PLAYERS; ++slot)
                if (actor && testapi::PlayerActor(slot) == actor)
                    return "P" + std::to_string(slot);
            auto it = S().links.find(actor);
            return it == S().links.end() || it->second.name.empty() ? "-" : it->second.name;
        };
        fprintf(S().file, "H %llu %s %s %.2f %d\n", (unsigned long long)NowMs(), name(victim).c_str(), name(attacker).c_str(),
                delta, applied ? 1 : 0);
    }

    void Begin(uint8_t*)
    {
        for (const auto& [xf, m] : S().moved)
        {
            // Only where the game has not written since.
            bool ours = true;
            for (int i = 0; i < 12 && ours; ++i)
                ours = F(xf + i / 3 * 16 + i % 3 * 4) == m.put[i];
            for (int i = 0; i < 12 && ours; ++i)
                StoreF(xf + i / 3 * 16 + i % 3 * 4, m.was[i]);
        }
        S().moved.clear();
    }

    void End(PPCContext& ctx, uint8_t* base)
    {
        if (!Active() || !InLevel() || !File())
            return;
        State& s = S();
        uint64_t now = NowMs();
        s.frame++;
        World(ctx, base, now);
        std::vector<std::pair<uint32_t, uint64_t>> actors = testapi::Names();
        std::unordered_set<uint32_t> ridden;
        std::vector<uint32_t> playerPlaces;
        for (uint32_t slot = 0; slot < Players() && slot < MAX_PLAYERS; ++slot)
            if (uint32_t player = testapi::PlayerActor(slot))
            {
                if (uint32_t titan = MountOf(LinksOf(player, now)))
                    ridden.insert(titan);
                playerPlaces.push_back(LoadBE32(player + 44));
            }
        // The names first: a row can name an actor that comes later in the lists.
        std::unordered_map<uint32_t, std::string> names;
        for (const auto& [actor, name] : actors)
            names[actor] = NameFor(actor, name, LinksOf(actor, now), ridden.count(actor) != 0);
        // The name a ridden titan keeps may be another actor's by now: that one is told apart.
        std::unordered_set<std::string> kept;
        for (uint32_t titan : ridden)
            if (auto it = names.find(titan); it != names.end())
                kept.insert(it->second);
        for (auto& [actor, name] : names)
            if (!ridden.count(actor) && kept.count(name))
                name += "+";
        auto named = [&](uint32_t actor) {
            auto it = names.find(actor);
            return it == names.end() ? std::string("-") : it->second;
        };
        const std::string& fault = Fault();
        for (const auto& [actor, sessionName] : actors)
        {
            uint32_t xf = LoadBE32(actor + 44);
            if (!Pointer(xf))
                continue;
            Links& l = LinksOf(actor, now);
            const std::string& name = names[actor];
            Row r;
            r.kind = Pointer(l.controller) ? LoadBE32(l.controller) : 0;
            if (!r.kind)
                continue;
            bool character = Character(r.kind), nearby = false;
            for (uint32_t at : playerPlaces)
                nearby |= Pointer(at) && std::abs(F(at + 48) - F(xf + 48)) + std::abs(F(at + 56) - F(xf + 56)) < NEAR_PLAYER;
            character = character && (nearby || r.kind == CRASH);
            // The rest changes seldom: a sixth of it a frame. Collectables are every frame: a drop is judged frame by frame.
            Last& last = s.last[name];
            last.seen = now;
            if (!character && r.kind != COLLECTABLE && last.written && (s.frame + actor / 16) % 6)
                continue;
            uint32_t mount = r.kind == CRASH ? MountOf(l) : 0;
            if (!fault.empty())
                Spoil(fault, xf, r.kind, name, mount);
            for (int i = 0; i < 3; ++i)
            {
                r.pos[i] = F(xf + 48 + i * 4);
                r.body[i] = l.physics ? F(l.physics + 148 + i * 4) : r.pos[i];
            }
            r.yaw = std::atan2(F(xf + 32), F(xf + 40)) * 57.29578f;
            r.parent = named(mount ? mount : ParentOf(l));
            if (l.context)
                if (uint32_t node = LoadBE32(l.context + 72), top = TreeOf(node); top)
                {
                    r.tree = LoadBE32(top + 12);
                    r.node = LoadBE32(node + 32) & 0xFFFF;
                    r.time = F(l.context + 132);
                    r.mode = LoadBE32(l.context + 148);
                }
            if (l.damageable)
                r.hp = F(LoadBE32(l.damageable + 64));
            if (l.jacking && Pointer(LoadBE32(l.jacking + 40)) && Pointer(LoadBE32(l.jacking + 44)))
            {
                float most = F(LoadBE32(l.jacking + 44));
                r.stun = most > 0 ? F(LoadBE32(l.jacking + 40)) / most : -1.0f;
                r.flags |= LoadBE32(l.jacking + 1116) == 2 ? 64 : 0;
            }
            if (l.render)
                r.flags |= 16 | (Byte(l.render + 24) & 0x40 ? 1 : 0);
            if (l.physics)
            {
                uint32_t cell = LoadBE32(l.physics + 64);  // IsOnGround (sub_821442B0): *(*(+64)) != 0
                r.flags |= 8 | (Pointer(cell) && LoadBE32(cell) ? 2 : 0);
            }
            for (uint32_t slot = 0; r.kind == CRASH && slot < Players(); ++slot)
                if (testapi::PlayerActor(slot) == actor)
                    r.flags |= (testapi::OnFoot(slot) ? 4 : 0) | (testapi::Out(slot) ? 32 : 0);
            if (character && r.kind != CRASH && r.kind != ACCESSORY)
                r.target = named(LoadBE32(l.controller + 192));
            if (l.prop)
            {
                uint32_t entity = LoadBE32(l.prop + 60), state = Pointer(entity) ? LoadBE32(entity + 20) : 0;  // sub_8214DFC0
                r.state = Pointer(state) ? int(LoadBE32(state + 64)) : -1;
            }
            // A collectable: 1-2 flying, 3 resting, 6 blinking, 4/5 picked up.
            if (r.kind == COLLECTABLE)
                r.state = int(LoadBE32(l.controller + 196));
            if (fault == "node" && mount && name != "P" + std::to_string(testapi::Slot()))
                r.node = 1;
            else if (fault == "vanish" && r.stun >= 0)
                r.flags &= ~1u;
            else if (fault == "late" && character && r.hp >= 0 && r.kind != CRASH)
            {
                auto& [shown, since] = s.hp.try_emplace(name, r.hp, now).first->second;
                if (shown == r.hp)
                    since = now;
                else if (now - since > 2500)
                    shown = r.hp, since = now;
                r.hp = shown;
            }
            if (last.written && now - last.written < (character || r.kind == COLLECTABLE ? STILL_MS : KEEP_MS) && Same(r, last.row))
                continue;
            Write(name, r, now);
            last.row = r;
            last.written = now;
        }
        for (auto it = s.last.begin(); it != s.last.end();)
            if (it->second.seen != now)
            {
                fprintf(s.file, "D %llu %s\n", (unsigned long long)now, it->first.c_str());
                it = s.last.erase(it);
            }
            else
                ++it;
        if (s.frame % 600 == 0)
        {
            std::unordered_set<uint32_t> alive;
            for (const auto& [actor, name] : actors)
                alive.insert(actor);
            std::erase_if(s.links, [&](const auto& l) { return !alive.count(l.first); });
            fflush(s.file);
        }
        // Now and then, what was found: a kind of behaviour nobody ever has is an offset that does not hold here.
        if (s.frame % 900 == 300)
        {
            int n[8]{};
            for (const auto& [actor, l] : s.links)
            {
                int i = 0;
                for (uint32_t b : { l.damageable, l.physics, l.jacking, l.render, l.prop, l.attachable, l.context })
                    n[i++] += b != 0;
            }
            Log("[mp][watch] selfcheck actors=%zu damageable=%d physics=%d jacking=%d render=%d stateprop=%d attachable=%d tree=%d",
                s.links.size(), n[0], n[1], n[2], n[3], n[4], n[5], n[6]);
        }
    }
}

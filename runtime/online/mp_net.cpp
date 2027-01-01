// Online multiplayer prototype, M1: the host -> client actor mirror (docs/internals/multiplayer.md).
//
// CRASH_MP_ROLE=host sends, CRASH_MP_HZ times a second (default 30), one UDP snapshot of the actors
// that changed since the last one (all of them once a second) to CRASH_MP_PEER:CRASH_MP_PORT
// (default 127.0.0.1:47810; the client's port is CRASH_MP_PORT + 1). CRASH_MP_ROLE=client receives
// them and, right after the game's own actor update (CActorManager::vf10), writes each actor's
// transform; CRASH_MP_SUPPRESS=ai,objectives also skips the client's CAIManager / CObjectiveManager
// updates (their state comes from the host).
//
// Actors (CStreamManager, see mp_stream.cpp): every room's actor list (room +344..+348) and the
// global room (sm +36, same layout). An actor is found on the other side by its 64-bit name hash at
// actor +8 (the name given to newActor; the same on both machines). actor +40 = its room,
// actor +44 -> its transform: a 4x4 matrix, rows 0-2 the axes, row 3 (+48) the position.
// Enemies run their own AI on both machines (same objectives, same names, same inputs for the
// players): their positions follow the records; their hitpoints are the host's (Hitpoints below).
//
// Wire record (88 bytes: these 64, raw floats, then where the character is in its fight tree; docs/internals/multiplayer.md has the compact layout):
//   u64 name hash, f32 matrix rows 0-3 xyz (48), f32 hitpoints (-1 = none known), u32 flags (bit 0 =
//   player, bit 1 = a player not on foot: joining or riding, its position is not where it plays)
//
// Players (2-8, CRASH_MP_PLAYERS; 5-8 experimental): the host is slot 0, each client its CRASH_MP_SLOT
// (1-7, UDP port + slot). Every machine plays its own slot as player 1 (camera, HUD, controller 0) and
// the other slots on players 2-8 in slot order, all native Crashes on foot from the start (mp_players.cpp). Each
// machine sends player 1's pad (the state the game read, "CMI2" packets: slot, sequence, the 12-byte
// XINPUT_GAMEPAD, its camera's forward and where its player is, at most every 30 ms; then its place and
// axes, or its titan's, with the time they were read); the host passes the
// clients' on to the other clients, and each machine gives every remote slot's pad to the controller
// of the player that slot is there. So every machine runs every Crash on the same inputs and the game
// plays the same moves (input mirroring); the local Crash answers at once (local prediction). The
// game walks a player relative to the camera, so a remote left stick is turned from the sender's
// camera to this one's. A player's position is its own machine's: the other machines correct their
// copy on foot to it every step (FollowPlayers, mp_follow.h), or through its physics (TeleportPlayer) when it is
// far away; nobody corrects its own player (CorrectRemotePlayers). The players
// stay within CRASH_MP_LEASH of each other when it is set (off by default; Leash, UpdateLocalPlayer).

#include "mp.h"
#include "mp_events.h"
#include "mp_objectives.h"
#include "mp_test.h"
#include "mp_watch.h"
#include "mp_actions.h"
#include "mp_colors.h"
#include "mp_drops.h"
#include "mp_movers.h"
#include "mp_follow.h"
#include "mp_hybrid.h"
#include "mp_lobby.h"
#include "mp_menu.h"
#include "mp_nat.h"
#include "mp_powerup.h"
#include "mp_tether.h"
#include "../diagnostics.h"
#include "../dev/dev_tools.h"
#include "../kernel/xinput_types.h"
#include "../kernel/kernel.h"
#include "../kernel/memory.h"
#include "../kernel/pc_input.h"
#include "../settings/skip_cinematics.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <deque>
#include <thread>
#include <unordered_set>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
static void CloseSocket(socket_t s) { closesocket(s); }
static bool SetNonBlocking(socket_t s) { u_long on = 1; return ioctlsocket(s, FIONBIO, &on) == 0; }
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
static constexpr socket_t INVALID_SOCKET = -1;
static void CloseSocket(socket_t s) { close(s); }
static bool SetNonBlocking(socket_t s) { return fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK) == 0; }
#endif

extern "C" PPC_FUNC(__imp__sub_82092668);  // CActorManager::vf10 (actors' update)
extern "C" PPC_FUNC(__imp__sub_82099058);  // CAIManager::vf10
extern "C" PPC_FUNC(__imp__sub_8220AC38);  // CObjectiveManager::vf10
extern "C" PPC_FUNC(__imp__sub_82248F88);  // CStatsManager::IncrementValueInt(this, stat, unsigned amount)
extern "C" PPC_FUNC(__imp__sub_822210E0);  // CCharacterObject::~CCharacterObject
PPC_EXTERN_FUNC(sub_82110448);             // CDamageableBehaviour::AdjustHitpoints(this, f1 = delta, r5 = damager)
PPC_EXTERN_FUNC(sub_8211FD78);  // CJackingBehaviour: stamina += f1
PPC_EXTERN_FUNC(sub_82093BE0);             // the damage result message (type 8; +16 kind, +28 actor, +32 param)
PPC_EXTERN_FUNC(sub_82093C48);             // its destructor
PPC_EXTERN_FUNC(sub_82090268);             // CActor: sends a message to its behaviours (actor, message)
PPC_EXTERN_FUNC(sub_820919F0);             // the actor delete request (PrepareForDelete; mp_sim.cpp's probe hook)
PPC_EXTERN_FUNC(sub_821FB4F0);             // the managers
PPC_EXTERN_FUNC(sub_821FA440);             // managers: subsystem r4
PPC_EXTERN_FUNC(sub_820972D0);             // CActionTeleport::CActionTeleport(msg, const Vector*, flags)
PPC_EXTERN_FUNC(sub_82097348);             // its destructor
PPC_EXTERN_FUNC(sub_82145358);             // CPhysicsBehaviour: the teleport message (type 40) handler
PPC_EXTERN_FUNC(sub_821B2950);             // CCameraManager: removes a camera interest (id, actor, behaviour)
PPC_EXTERN_FUNC(sub_8222C2D8);             // character drawable (+348): sets its base palette

namespace
{
    constexpr uint32_t MAGIC = 0x434D5033;  // "CMP3"
    constexpr uint32_t INPUT_MAGIC = 0x434D4932;  // "CMI2"
    // A client player's hit on an actor the host mirrors: magic, slot, sequence, the actor's name (2 words), the
    // delta (float), the strength its stage needed there (float, DAMAGEABLE_STRENGTH). Sent twice (UDP); the host
    // keeps the sequences it applied.
    constexpr uint32_t HIT_MAGIC = 0x434D4831;  // "CMH1"
    constexpr size_t HIT_PACKET = 28;
    // Host: a hit took an actor's hitpoints to 0 (a breakable's next stage, a death): magic, sequence, the slot whose
    // machine already has it (or ~0), the actor's name (2 words), the strength its stage needed on the host (float),
    // the hit's delta (float) and the titan that dealt it (its name, 0 if none): a titan's heavy blow takes a
    // breakable several stages at once. Sent twice; each client lands it once (LandHit).
    constexpr uint32_t STAGE_MAGIC = 0x434D4231;  // "CMB1"
    constexpr size_t STAGE_PACKET = 36;
    // magic, slot, sequence, the pad, camera forward (x, z), the player's position (x, y, z), in play
    constexpr size_t PAD_PACKET = 12 + 12 + 8 + 12 + 4;
    // On a titan (bit 1 of "in play") there follow: this machine's clock (ms) and the titan's transform (12 floats).
    // Its rider's machine moves it: the others put theirs there.
    constexpr size_t RIDE_PACKET = PAD_PACKET + 4 + 48;
    constexpr uint32_t GAME_DATABASE = 0x824A76A4;  // CGameDatabase: players at +16 / +20
    constexpr uint32_t CRASH_TABLE = 0x8249D778;    // Crash* [2], by player index
    constexpr size_t RECORD = 88;
    constexpr size_t HEADER = 16;           // magic, sequence, level << 16 | record count, the host's clock (ms)
    // The level a machine has up: its index + 1 (0: unknown). State records carry it beside their count, pads in bits
    // 8-15 of their "in play" word. What comes from another level is not used: its actors and places are not here.
    constexpr uint32_t LEVEL_MANAGERS = 0x824A7A24, LEVEL_INDEX = 24;
    constexpr uint64_t FOLLOW_LEVEL_MS = 5000;  // the host elsewhere this long: the client loads the host's level
    constexpr size_t MAX_PACKET = 1200;     // under the usual internet MTU
    constexpr uint32_t CACTOR_VTABLE = 0x820007A4;
    // CDamageableBehaviour: its actor at +28, -> hitpoints at +64 (dev/dev_cheats.cpp)
    // DAMAGEABLE_STRENGTH: the strength a hit needs to deal damage, set by a breakable's stage (BreakableBase,
    // sub_8214FF10): 0 for a big mojo plant's first two, 15 (a titan's) for its last.
    constexpr uint32_t BEHAVIOUR_ACTOR = 28, DAMAGEABLE_HITPOINTS = 64, DAMAGEABLE_STRENGTH = 136;
    constexpr uint32_t DAMAGEABLE_VTABLE = 0x8201145C;  // CDamageableBehaviour
    constexpr uint32_t PHYSICS_VTABLE = 0x8201563C;     // CPhysicsBehaviour
    // CJackingBehaviour, the titans' stun meter (dev/dev_cheats.cpp): current and maximum behind pointers,
    // state 0 = up, 2 = stunned (can be jacked).
    constexpr uint32_t JACKING_VTABLE = 0x820123B4, JACKING_STAMINA = 40, JACKING_MAX = 44, JACKING_STATE = 1116;
    // Classes the client removes when the host no longer has them (ApplyRemovals): Collectable (pickups, mojo),
    // Fodder (enemies). The probe showed the host's pickups leave through Collectable::vf25 / sub_821514E0 -> sub_820919F0.
    constexpr uint32_t COLLECTABLE_VTABLE = 0x82016A6C, FODDER_VTABLE = 0x82017D5C, BREAKABLE_VTABLE = 0x82016794;
    constexpr uint32_t REMOVE_AFTER = 5;
    // A client's pickup: told to the host (EVENT_PICKUP, u64 name), which waits PICKUP_WAIT_MS for its own copy of
    // that player to take it and then brings the item to the player, for PICKUP_FOR_MS.
    constexpr uint8_t EVENT_PICKUP = 16;
    // Retired (was: u32 amount per increment). The mojo count is the host's alone: every source of it also happens
    // on the host (a client's hits and pickups are applied there), so the increments are not sent any more.
    constexpr uint8_t EVENT_MOJO = 17;
    // host -> client: u32 mojo total, u32 mojo room score. Sent when it changes (at most every MOJO_SAY_MS) and every MOJO_TOTAL_MS.
    // A client sets its total to it, up or down, and adds none of its own (sub_82248F88).
    constexpr uint8_t EVENT_MOJO_TOTAL = 21;
    constexpr uint64_t MOJO_SAY_MS = 100, MOJO_TOTAL_MS = 2000;
    constexpr uint32_t STATS_MANAGER = 16, STAT_MOJO = 21, STATS = 93;
    constexpr uint32_t STAT_FAKE_MOJO = 24;  // the mojo rooms' score
    constexpr uint32_t SHARED_STATS[2] = { STAT_MOJO, STAT_FAKE_MOJO };  // the host's, in EVENT_MOJO_TOTAL's order
    // u64 name: an enemy's body is gone on the host. A client's corpse of it goes at once (its drops come then).
    constexpr uint8_t EVENT_GONE = 18;
    // client -> host, for its own player's hits. STUN: u64 name, f32 delta of a titan's meter. REACT: u64 name, then
    // the move it took (node and exit, the tree: 3 words).
    constexpr uint8_t EVENT_STUN = 19, EVENT_REACT = 20;
    constexpr uint64_t OWN_HIT_MS = 250;
    constexpr uint64_t PICKUP_WAIT_MS = 500, PICKUP_RETRY_MS = 300, PICKUP_FOR_MS = 4000;
    constexpr float PICKUP_REACH = 6.0f;
    // Client: a character further than this from the host's record goes there through its physics, at most
    // every CHARACTER_SNAP_MS (CRASH_MP_CHARACTER_SNAP, units).
    constexpr float CHARACTER_SNAP = 0.75f;
    constexpr uint64_t CHARACTER_SNAP_MS = 200;

    // Heap pointers the game hands out: virtual (0x40000000..) or physical (0xA0000000..) memory.
    bool GuestPointer(uint32_t p) { return (p >= 0x40000000 && p < 0x7F000000) || (p >= 0xA0000000 && p < 0xC0000000); }

    enum class Role { None, Host, Client };

    // Players by slot (the host 0, clients 1-7) and by local index (the game's player index on this
    // machine): each machine plays its own slot as player 1 (camera, HUD, controller 0); the other
    // slots follow in order on players 2-8. Every machine spawns the players in the same order with
    // the same names, so a host record of player index g is slot g.
    uint32_t LocalIndex(uint32_t mine, uint32_t slot) { return slot == mine ? 0 : slot < mine ? slot + 1 : slot; }
    uint32_t SlotOf(uint32_t mine, uint32_t index) { return index == 0 ? mine : index - 1 < mine ? index - 1 : index; }

    uint32_t PlayerActor(uint32_t index)
    {
        uint32_t crash = mp::PlayerCrash(index);
        uint32_t physics = crash ? LoadBE32(crash + 0xDC) : 0;
        uint32_t actor = GuestPointer(physics) ? LoadBE32(physics + 96) : 0;
        return GuestPointer(actor) ? actor : 0;
    }

    struct Record
    {
        uint64_t name = 0;
        float m[12]{};     // rows 0-3, xyz
        float hitpoints = -1;
        float stun = -1;   // a titan's stamina as a fraction: 0 = stunned, -1 = none (or ridden)
        uint32_t flags = 0;
        mp::follow::Node node;  // its last move (mp_actions.h)
        uint64_t at = 0;   // client: when it came (an actor the host no longer has is forgotten, RECORD_KEEP_MS)
    };

    constexpr uint64_t RECORD_KEEP_MS = 3000;  // the host sends every actor at least once a second

    // Client: where a character is drawn. The records come 30 times a second (bunched or late on a busy machine)
    // and written as they came a moving one advanced in jumps: it moves at the speed between its last two records
    // and closes on the newest one over a few frames. CRASH_MP_CHARACTER_SMOOTH=0 (tests): as they come.
    struct Shown
    {
        float pos[3]{}, record[3]{}, velocity[3]{};
        float axes[9]{};  // the record's rotation, for PlaceAgain
        float body[3]{};  // where the physics step had it, under the picture
        bool placed = false, hasBody = false;
        uint64_t recordAt = 0, at = 0;
    };
    constexpr float SMOOTH_MS = 50.0f, SMOOTH_PAST = 3.0f, FASTEST = 30.0f;
    constexpr float FOLLOW_PAST = 0.05f, OWN_TITAN_PAST = 4.0f;

    // CRASH_MP_TRACE: how evenly the enemies and the other players move on this machine's screen, from the
    // transforms a frame starts with (what the last one drew). A frame is uneven when its step is not the last
    // one's, scaled by the frame times, within ROUGH units. The host's enemies are the game's own motion.
    struct Motion
    {
        float pos[3]{}, step[3]{}, dt = 0;
        uint64_t at = 0;
    };
    struct Evenness
    {
        uint64_t moving = 0, uneven = 0, overwritten = 0;
    };
    constexpr float ROUGH = 0.05f;

    // Accessories (an enemy's hat, goggles) are put on their owner by the game, from the owner's own move message:
    // mirrored apart they floated in front of its face. CRASH_MP_ACCESSORIES=1 (tests): mirrored, as before.
    constexpr uint32_t ACCESSORY_VTABLE = 0x8201662C;
    bool MirrorAccessories()
    {
        static const bool on = [] {
            const char* e = getenv("CRASH_MP_ACCESSORIES");
            return (e && !strcmp(e, "1")) || !mp::follow::Enabled();
        }();
        return on;
    }

    // The characters the AI moves: the behaviour controller (actor +0x1C) of an NPCBase (Fodder, the
    // jackable titans, Boss...; private/symbols/rtti.json). Only theirs are mirrored by transform: every
    // other actor runs the same on every machine, and the props a player stands on are physics bodies
    // (Platform: the mushroom pads, teeters, whumpa bridges) that the host's transform held still under a
    // player the host's world had elsewhere: a pad far from the host never bounced. Not the Projectile
    // class (thrown weapons: each machine's own, reused round-robin by the launchers).
    // CRASH_MP_MIRROR=all (tests): every actor, as before.
    bool IsCharacter(uint32_t actor)
    {
        static const bool all = [] {
            const char* e = getenv("CRASH_MP_MIRROR");
            return e && !strcmp(e, "all");
        }();
        if (all)
            return true;
        uint32_t controller = LoadBE32(actor + 0x1C);
        if (!GuestPointer(controller))
            return false;
        switch (LoadBE32(controller))
        {
        case 0x82017B04:  // NPCBase
        case 0x82017B8C:  // NPCBaseJackable
        case 0x82017D5C:  // Fodder
        case 0x82017E5C:  // Strong
        case 0x82017F0C:  // Bear
        case 0x82017DDC:  // Projectile: the jackable ones that shoot (Parafox), an enemy and not a shot
        case 0x82017CDC:  // Captain
        case 0x82017C5C:  // Boss
            return true;
        case ACCESSORY_VTABLE:
            return MirrorAccessories();
        }
        return false;
    }

    // 0 hitpoints is death only for the small enemies (Fodder): a big one (Strong and the other titans) goes to 0
    // with a hard enough hit and fights on, so it stays the host's to move.
    bool DiesAtZero(uint32_t actor)
    {
        uint32_t controller = LoadBE32(actor + 0x1C);
        return GuestPointer(controller) && LoadBE32(controller) == FODDER_VTABLE;
    }

    bool IsAccessory(uint32_t actor)
    {
        uint32_t controller = LoadBE32(actor + 0x1C);
        return GuestPointer(controller) && LoadBE32(controller) == ACCESSORY_VTABLE;
    }

    struct Net
    {
        Role role = Role::None;
        socket_t sock = INVALID_SOCKET;
        int localPort = 0;
        // The I/O thread (IoLoop) owns the receiving; game packets wait here for the game thread.
        struct Packet
        {
            sockaddr_in from;
            std::vector<uint8_t> data;
            uint64_t due = 0;  // not read before (the simulated latency)
        };
        std::mutex queueMutex;
        std::deque<Packet> queue;
        std::thread io;
        std::atomic<bool> ioRun{ false };
        bool wasInLevel = false;
        uint32_t level = 0;                           // up here
        uint32_t peerLevel[mp::MAX_PLAYERS]{};        // each peer's, from its pads
        uint32_t hostLevel = 0;                       // client: from the host's state
        uint64_t hostLevelAt = 0, elsewhereSince = 0;
        // Relay (no-port-forward / CGNAT): packets wrapped and sent to a relay, which forwards by room.
        sockaddr_in relay{};
        uint32_t relayRoom = 0;
        bool useRelay = false;
        uint64_t lastRelayKeepalive = 0;
        sockaddr_in peer{};       // client: the host
        sockaddr_in clients[mp::MAX_PLAYERS]{};  // host: each client's address (slot 1-7), learnt from its pads
        bool lobbyClient[mp::MAX_PLAYERS]{};     // host: that address came from the lobby: pads from elsewhere are dropped
        uint32_t slot = 0, players = 2;
        int hz = 30;
        bool suppressAi = false, suppressObjectives = false;
        uint32_t sequence = 0;
        uint64_t lastSend = 0, lastFull = 0, lastStats = 0, lastSyncCheck = 0;
        // host: what was last sent per actor; stats
        std::unordered_map<uint64_t, Record> sent;
        std::unordered_map<uint64_t, uint64_t> changedAt;  // when each last changed: sent every time for a while after
        // client: next to the host's player already in this level (Join), and the last try
        bool joined = false;
        uint64_t joinAt = 0, joinSince = 0;
        uint32_t joinAside = 0;
        // the last places the host's player stood on the ground, a step apart (padMutex)
        std::deque<std::array<float, 3>> hostTrail;
        float hostSteps[3]{};  // its last heights
        bool riding[mp::MAX_PLAYERS]{};  // by slot: its machine says it is on a titan (padMutex)
        uint64_t bytes = 0, packets = 0, records = 0, snapshots = 0, frames = 0;
        size_t lastActorCount = 0;
        // client: newest record per actor, local actor per name
        std::unordered_map<uint64_t, Record> latest;
        std::unordered_map<uint64_t, uint32_t> local;
        uint64_t applied = 0, missing = 0, received = 0;
        float maxDrift = 0;  // client: the largest distance between a character and the host's record before the write
        uint32_t lastSequence = 0, lost = 0;
        uint64_t lastSyncTrace = 0, lastPacketAt = 0, teleports = 0, lastPrune = 0;
        // M2: the client's pad on the host / sent by the client
        std::mutex padMutex;  // the pads and the clients' addresses (the input thread reads them)
        XINPUT_GAMEPAD remotePad[mp::MAX_PLAYERS]{};  // by slot
        // by slot: the buttons pressed in any pad received since RemotePad last read them (a tap that starts and
        // ends between two frames is still a press; remotePad only keeps the newest)
        uint16_t remotePress[mp::MAX_PLAYERS]{};
        float remoteForward[mp::MAX_PLAYERS][2]{};    // by slot: the sender's camera forward (x, z) its stick was read with
        // by slot: where the sender's player was when it sent its pad (its machine moves it: the others
        // correct their copy to it, CorrectRemotePlayers), and whether it was in play
        float remotePos[mp::MAX_PLAYERS][3]{};
        bool remoteInPlay[mp::MAX_PLAYERS]{};
        bool playedHere[mp::MAX_PLAYERS]{};  // host: seen playing in this level (until it ends)
        uint64_t remotePosAt[mp::MAX_PLAYERS]{};
        // the game thread's view of player 1 for the input reads (LocalPad, Leash): where it is, in play,
        // and the way away from the others when it is past the leash (0, 0 within it)
        float myPos[3]{}, awayX = 0, awayZ = 0;
        bool myInPlay = false;
        // Game thread: until when the players are not where they play (a cutscene and the game's placing after it:
        // CUTSCENE_QUIET_MS). Their places then are parking spots: sent as such they pulled the copies elsewhere
        // 160 units away for a moment (a player "born" far ahead).
        uint64_t quietUntil = 0;
        uint64_t remotePadAt[mp::MAX_PLAYERS]{}, padSequence[mp::MAX_PLAYERS]{}, padPackets = 0;
        XINPUT_GAMEPAD lastSentPad{};
        uint64_t lastPadSend = 0, sentPadSequence = 0;
        uint16_t localPress = 0;    // buttons pressed since the last send (kept until one goes out)
        uint16_t lastPollButtons = 0;  // the buttons at the last poll (press = down now, not down before)
        float snap = 1.0f;  // a remote player's position error corrected through the physics
        uint32_t lookDone[mp::MAX_PLAYERS] = {};  // the players' drawables whose colour was set (by local index)
        uint64_t lastSnap[mp::MAX_PLAYERS] = {};  // client: last correction of each player (by local index)
        float lastRecordPos[mp::MAX_PLAYERS][3] = {}, lastLocalPos[mp::MAX_PLAYERS][3] = {};  // client: to tell a standing player
        uint64_t recordMovedAt[mp::MAX_PLAYERS] = {}, localMovedAt[mp::MAX_PLAYERS] = {};
        // Each actor's damageable behaviour, learnt from AdjustHitpoints (it sets every character's
        // hitpoints when it comes up); client: the host's hitpoints being applied, damage dropped
        std::unordered_map<uint32_t, uint32_t> damageables;
        std::unordered_map<uint32_t, uint32_t> jackings;         // each actor's stun meter, 0 = none (FindJacking)
        std::unordered_map<uint32_t, uint32_t> physics;          // client: each character's physics behaviour (FindPhysics)
        std::unordered_map<uint64_t, uint64_t> characterSnapAt;  // client: a character's last move through its physics
        std::unordered_map<uint64_t, Shown> shown;              // client: where each character is drawn
        std::unordered_map<uint64_t, Motion> motion;            // trace: the last frame of each, for Evenness
        Evenness enemyMotion, playerMotion;
        uint64_t lastMotionLog = 0;
        float characterSnap = CHARACTER_SNAP;
        uint64_t characterSnaps = 0;
        bool applyingHitpoints = false;
        float recordHitpoints[mp::MAX_PLAYERS] = {-1, -1, -1, -1, -1, -1, -1, -1};
        uint32_t interests[mp::MAX_PLAYERS]{};  // the players' camera interests (LocalCamera)
        float lastSnapPos[mp::MAX_PLAYERS][3]{};  // client: the last correction's target, and how many went there in a row
        uint32_t snapRepeats[mp::MAX_PLAYERS]{};  // trace: the host's last hitpoints (fraction) for each player
        uint64_t hitpointsApplied = 0, damageDropped = 0;
        // Host: actors whose hitpoints reached 0 (name -> until when): their records say 0 for BROKEN_HOLD_MS. A
        // mojo plant's go 1 -> 0 -> 1 (broken, then the stump's) within a frame, so a snapshot never saw the 0
        // and the plants a client hit broke on the host only.
        std::unordered_map<uint64_t, uint64_t> brokenUntil;
        // Client: when the host's 0 was applied to an actor (name): once per hold, the stump (hitpoints back at
        // 1 at once) is not broken again.
        std::unordered_map<uint64_t, uint64_t> brokenAt;
        std::unordered_map<uint64_t, uint64_t> zeroSince;  // when the records' 0 for an actor began
        // Client: its own player's hits (Hitpoints): the actor's hitpoints are this machine's until then (the
        // host's records are a round trip behind), and the HIT packets' sequence.
        std::unordered_map<uint64_t, uint64_t> predictedUntil;
        uint32_t hitSequence = 0;
        // Host: the clients' hits to apply (game thread), the sequences applied per slot, and the one being
        // applied (its damage counts although a remote player's copy deals it).
        struct Hit
        {
            uint32_t slot = 0;
            uint64_t name = 0;
            float delta = 0, strength = 0;
        };
        std::vector<Hit> hits;
        struct Reaction
        {
            uint64_t name = 0;
            float stun = 0;
            mp::follow::Node node;
        };
        std::vector<Reaction> reactions;  // host: the clients' STUN and REACT events
        struct LastHit
        {
            int player = -1;  // index here
            uint64_t at = 0;
        };
        std::unordered_map<uint32_t, LastHit> lastHit;  // by actor
        // A stun meter drain whose hitter the damage that follows it in the same frame will tell (Stun, SettleStuns).
        struct Drain
        {
            uint32_t jacking = 0, actor = 0;
            float delta = 0;
            int player = -1;
        };
        std::vector<Drain> drains;
        bool applyingStun = false;
        std::deque<uint32_t> hitsDone[mp::MAX_PLAYERS];
        bool applyingHit = false;
        uint32_t hitSlot = ~0u;  // the slot whose hit is being applied
        // Host: the STAGE packets' sequence. Client: the stages to land (names) and the sequences landed.
        uint32_t stageSequence = 0;
        struct Stage
        {
            uint64_t name = 0;
            float strength = 0, delta = 0;
            uint64_t titan = 0;  // the titan that hit, if one did
        };
        std::vector<Stage> stages;
        std::deque<uint32_t> stagesDone;
        uint64_t hitsApplied = 0, copyHitsDropped = 0;
        // World digest (diagnostic, hybrid only; CRASH_MP_DIGEST_MS, 0 = off): host: when it last sent one. Client:
        // the digest being received (its chunks by index), the last complete one, and the names that differed on
        // the last comparison (a difference seen twice in a row is reported as persistent: a transient is not).
        uint64_t lastDigest = 0, digests = 0, digestsPersistent = 0;
        // Client: when the last complete digest was accepted (or the level was entered), and whether the log has
        // already said that none came for DIGEST_STALL_MS.
        uint64_t digestAt = 0;
        bool digestStalled = false;
        struct Digest
        {
            uint32_t tick = 0;
            uint8_t chunks = 0;
            std::vector<std::vector<mp::hybrid::DigestEntry>> parts;
            std::vector<bool> got;
            bool ready = false;
            std::vector<mp::hybrid::DigestEntry> entries;
        } digest;
        std::unordered_set<uint64_t> lastMismatch;
        // Client: a removable actor the host lacks, counted over digests (absentFor); two in a row go to pendingRemove
        std::unordered_map<uint64_t, uint32_t> absentFor;
        std::vector<uint64_t> pendingRemove;
        uint64_t removals = 0;
        bool removing = false;  // inside ApplyRemovals: those deletions are not pickups
        struct Pickup
        {
            uint64_t name = 0, due = 0, until = 0;
            uint32_t slot = 0;
        };
        std::vector<Pickup> pickups;  // host
        uint32_t mojoSent[2]{};       // host: the totals it last said (SHARED_STATS order)
        uint64_t mojoTotalAt = 0;     // host: when it last said it
        uint32_t hostMojo[2]{};       // client: the host's totals, as it last said them (SHARED_STATS order)
        bool hostMojoKnown = false;   // client: a total came from the host in this level (none is lowered before)
        std::unordered_set<uint64_t> hostHad;  // client: items the host's digests have listed
        uint32_t levelDigests = 0;    // client: world digests compared in this level
        std::unordered_map<uint64_t, uint32_t> movedFor;  // client: digests in a row a collectable was off the host's place
        // Client: a GONE from the host for a name, the host's clock when it was sent and when it came here. Records
        // sent before that clock are the actor that is gone, not a new one with the same name (ReceiveRecords).
        struct Gone
        {
            uint32_t host = 0;
            uint64_t at = 0;
        };
        std::unordered_map<uint64_t, Gone> goneAt;
        // Client: an enemy this machine's game deleted without the host's GONE (it died here): when. Its name's
        // newer records wait (FollowHost) until the host's new actor with that name is clear of it.
        std::unordered_map<uint64_t, uint64_t> diedHere;
        std::vector<uint64_t> forgetNext;  // client: names whose latest record is dropped at the next ClientApply
        std::atomic<bool> newSession{ false };  // SetRole (any thread); the game thread starts the streams again
        uint32_t gone = 0;                      // host: slots whose player left (bits)
    };

    uint32_t Get32(const uint8_t* p);

    bool SameAddress(const sockaddr_in& a, const sockaddr_in& b)
    {
        return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
    }

    constexpr uint32_t RELAY_MAGIC = 0x434D5231;  // "CMR1"
    constexpr size_t RELAY_HEADER = 10;            // magic(4) + room(4) + kind(1) + slot(1)
    constexpr uint8_t RELAY_DATA = 0;
    constexpr uint8_t RELAY_KEEPALIVE = 1;
    constexpr uint8_t RELAY_JOIN = 2;              // client -> relay: please forward me
    constexpr uint8_t RELAY_HOST = 3;              // host -> relay: create/claim room

    void Put32(uint8_t* p, uint32_t v)
    {
        p[0] = uint8_t(v >> 24);
        p[1] = uint8_t(v >> 16);
        p[2] = uint8_t(v >> 8);
        p[3] = uint8_t(v);
    }

    bool RelayPacket(const Net& n, const sockaddr_in& from)
    {
        return n.useRelay && SameAddress(from, n.relay);
    }

    void SendRaw(Net& n, const sockaddr_in& to, const void* data, size_t size)
    {
        if (n.sock != INVALID_SOCKET)
            sendto(n.sock, static_cast<const char*>(data), int(size), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
    }

    void SendRelay(Net& n, uint8_t kind, const void* data, size_t size)
    {
        if (!n.useRelay || n.sock == INVALID_SOCKET)
            return;
        std::vector<uint8_t> buf(RELAY_HEADER + size);
        Put32(buf.data(), RELAY_MAGIC);
        Put32(buf.data() + 4, n.relayRoom);
        buf[8] = kind;
        buf[9] = uint8_t(n.slot);
        if (size)
            memcpy(buf.data() + RELAY_HEADER, data, size);
        SendRaw(n, n.relay, buf.data(), buf.size());
    }

    // Lobby packets on the I/O thread, STUN answers to mp_nat, the rest queued for the game thread (at
    // most 4096: a game thread that stopped reading, in the menus, keeps only the newest). An address
    // sending more than 600 packets in a second (a game sends ~100) is not heard for the rest of it.
    int EnvInt(const char* name)
    {
        const char* value = getenv(name);
        return value ? std::max(atoi(value), 0) : 0;
    }

    void IoLoop(Net* n)
    {
        std::vector<uint8_t> buffer(2048);
        std::unordered_map<uint64_t, uint32_t> counts;
        uint64_t second = 0;
        while (n->ioRun.load())
        {
            if (n->useRelay)
            {
                uint64_t now = mp::NowMs();
                if (now - n->lastRelayKeepalive >= 5000)
                {
                    uint8_t kind = n->role == ::Role::Host ? RELAY_HOST : RELAY_JOIN;
                    SendRelay(*n, kind, nullptr, 0);
                    n->lastRelayKeepalive = now;
                }
            }
            if (mp::NowMs() / 1000 != second)
                second = mp::NowMs() / 1000, counts.clear();
            fd_set set;
            FD_ZERO(&set);
            FD_SET(n->sock, &set);
            timeval wait{ 0, 50000 };
            if (select(int(n->sock) + 1, &set, nullptr, nullptr, &wait) > 0)
            {
                for (;;)
                {
                    sockaddr_in from{};
                    socklen_t fromSize = sizeof(from);
                    int got = int(recvfrom(n->sock, reinterpret_cast<char*>(buffer.data()), int(buffer.size()), 0,
                                           reinterpret_cast<sockaddr*>(&from), &fromSize));
                    if (got <= 0)
                        break;
                    uint64_t sender = uint64_t(from.sin_addr.s_addr) << 16 | from.sin_port;
                    if (++counts[sender] > 600 || counts.size() > 4096)
                        continue;

                    const uint8_t* payload = buffer.data();
                    int payloadLen = got;
                    sockaddr_in packetFrom = from;
                    bool fromRelay = false;
                    if (n->useRelay && SameAddress(from, n->relay) && got >= int(RELAY_HEADER) && Get32(buffer.data()) == RELAY_MAGIC)
                    {
                        uint32_t room = Get32(buffer.data() + 4);
                        uint8_t kind = buffer.data()[8];
                        if (room != n->relayRoom || kind != RELAY_DATA)
                            continue;
                        payload = buffer.data() + RELAY_HEADER;
                        payloadLen = got - int(RELAY_HEADER);
                        fromRelay = true;
                        packetFrom = from;  // relay address: replies go through the relay anyway
                    }

                    if (mp::nat::OnPacket(payload, size_t(payloadLen)))
                        continue;
                    if (n->useRelay && !fromRelay)
                        continue;  // in relay mode, only relay-delivered game/lobby packets
                    if (payloadLen >= 4 && Get32(payload) == mp::lobby::MAGIC)
                    {
                        mp::lobby::OnPacket(ntohl(packetFrom.sin_addr.s_addr), ntohs(packetFrom.sin_port), payload, size_t(payloadLen));
                        continue;
                    }
                    std::lock_guard<std::mutex> lock(n->queueMutex);
                    if (n->queue.size() >= 4096)
                        n->queue.pop_front();
                    // Tests on one PC: CRASH_MP_LAG=<ms> holds every game packet received that long (one way),
                    // CRASH_MP_JITTER=<ms> up to that much longer, CRASH_MP_LOSS=<percent> drops some.
                    static const int lag = EnvInt("CRASH_MP_LAG"), jitter = EnvInt("CRASH_MP_JITTER"),
                                     loss = EnvInt("CRASH_MP_LOSS");
                    if (loss && rand() % 100 < loss)
                        continue;
                    uint64_t due = mp::NowMs() + lag + (jitter ? rand() % (jitter + 1) : 0);
                    n->queue.push_back({ packetFrom, std::vector<uint8_t>(payload, payload + payloadLen), due });
                }
            }
            mp::lobby::IoTick();
        }
    }

    bool OpenSocket(Net& n, int port)
    {
#ifdef _WIN32
        static bool started = [] {
            WSADATA wsa;
            return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
        }();
        (void)started;
#endif
        n.sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_ANY);
        local.sin_port = htons(uint16_t(port));
        if (n.sock == INVALID_SOCKET || bind(n.sock, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0 || !SetNonBlocking(n.sock))
        {
            Log("[mp] net: no UDP socket on port %d", port);
            if (n.sock != INVALID_SOCKET)
                CloseSocket(n.sock);
            n.sock = INVALID_SOCKET;
            return false;
        }
        int on = 1;
        setsockopt(n.sock, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof(on));
        socklen_t size = sizeof(local);
        getsockname(n.sock, reinterpret_cast<sockaddr*>(&local), &size);
        n.localPort = ntohs(local.sin_port);
        n.ioRun = true;
        n.io = std::thread(IoLoop, &n);
        return true;
    }

    // A queued game packet (game thread).
    bool PopPacket(Net& n, uint8_t* buffer, size_t capacity, int& got, sockaddr_in& from)
    {
        std::lock_guard<std::mutex> lock(n.queueMutex);
        if (n.queue.empty() || n.queue.front().due > mp::NowMs())
            return false;
        Net::Packet& packet = n.queue.front();
        got = int(std::min(capacity, packet.data.size()));
        memcpy(buffer, packet.data.data(), size_t(got));
        from = packet.from;
        n.queue.pop_front();
        return true;
    }

    Net& N()
    {
        static Net& net = *[] {
            Net* made = new Net;
            Net& n = *made;
            const char* role = getenv("CRASH_MP_ROLE");
            if (!mp::Enabled() || !role)
                return made;
            n.role = !strcmp(role, "host") ? Role::Host : !strcmp(role, "client") ? Role::Client : Role::None;
            if (n.role == Role::None)
                return made;
            if (const char* hz = getenv("CRASH_MP_HZ"))
                n.hz = std::max(1, atoi(hz));
            n.players = mp::Players();
            if (n.role == Role::Client)
            {
                const char* slot = getenv("CRASH_MP_SLOT");
                n.slot = uint32_t(std::clamp(slot ? atoi(slot) : 1, 1, int(n.players) - 1));
            }
            if (const char* snap = getenv("CRASH_MP_SNAP"))
                n.snap = float(atof(snap));
            if (const char* snap = getenv("CRASH_MP_CHARACTER_SNAP"))
                n.characterSnap = float(atof(snap));
            if (const char* s = getenv("CRASH_MP_SUPPRESS"))
            {
                n.suppressAi = strstr(s, "ai") != nullptr;
                n.suppressObjectives = strstr(s, "objectives") != nullptr;
            }
            int port = 47810;
            if (const char* p = getenv("CRASH_MP_PORT"))
                port = atoi(p);
            const char* peer = getenv("CRASH_MP_PEER");
            if (!OpenSocket(n, port + int(n.slot)))
            {
                n.role = Role::None;
                return made;
            }
            n.peer.sin_family = AF_INET;
            n.peer.sin_port = htons(uint16_t(port));
            inet_pton(AF_INET, peer && *peer ? peer : "127.0.0.1", &n.peer.sin_addr);
            // Until a client's first pad arrives the host sends to CRASH_MP_PEER (127.0.0.1) port + slot.
            for (uint32_t k = 1; k < n.players; ++k)
            {
                n.clients[k] = n.peer;
                n.clients[k].sin_port = htons(uint16_t(port + k));
            }
            Log("[mp] net: %s (player %u of %u) on UDP %d, peer %s, %d Hz, suppress ai %d objectives %d",
                n.role == Role::Host ? "host" : "client", n.slot + 1, n.players, n.localPort,
                peer && *peer ? peer : "127.0.0.1", n.hz, int(n.suppressAi), int(n.suppressObjectives));
            return made;
        }();
        return net;
    }

    float LoadF(uint32_t guest)
    {
        uint32_t bits = LoadBE32(guest);
        float f;
        memcpy(&f, &bits, 4);
        return f;
    }

    // The view camera's forward on the ground (x, z): CRenderManager (manager 12) +356 = the
    // pure3d::VectorCamera, its direction at +228. The game walks a player along stick.x * right +
    // stick.y * forward with right = (forward.z, -forward.x) (input::StickToWorld sub_821EBC70,
    // sub_82253818): a remote player's stick only means the same direction under the same camera.
    bool CameraForward(float& x, float& z)
    {
        uint32_t render = LoadBE32(0x824A7A24 + 28 + 4 * 12);
        uint32_t camera = GuestPointer(render) || (render >= 0x82000000 && render < 0x83000000) ? LoadBE32(render + 356) : 0;
        if (!GuestPointer(camera) && !(camera >= 0x82000000 && camera < 0x83000000))
            return false;
        x = LoadF(camera + 228);
        z = LoadF(camera + 236);
        float length = std::sqrt(x * x + z * z);
        if (!(length > 1e-3f) || !std::isfinite(length))
            return false;
        x /= length;
        z /= length;
        return true;
    }

    void StoreF(uint32_t guest, float f)
    {
        uint32_t bits;
        memcpy(&bits, &f, 4);
        StoreBE32(guest, bits);
    }

    uint64_t RawName(uint32_t actor) { return (uint64_t(LoadBE32(actor + 8)) << 32) | LoadBE32(actor + 12); }

    // Client: this machine's name of an actor -> the host's (PairCharacters). Empty on a host.
    std::unordered_map<uint64_t, uint64_t> g_alias;

    // An actor's name in the session.
    uint64_t NameOf(uint32_t actor)
    {
        if (uint64_t ridden = mp::actions::RiddenName(actor))
            return ridden;
        uint64_t name = RawName(actor);
        if (g_alias.empty())
            return name;
        auto it = g_alias.find(name);
        return it == g_alias.end() ? name : it->second;
    }

    // Every actor the stream manager holds: the global room and each room.
    std::vector<uint32_t> Actors()
    {
        std::vector<uint32_t> out;
        uint32_t sm = mp::StreamManager();
        // Only with the level up: a current room and player 1 (the lists fill while loading).
        if (!sm || !LoadBE32(sm + 636) || mp::PlayerActors().empty())
            return out;
        std::vector<uint32_t> rooms{sm + 36};
        for (uint32_t p = LoadBE32(sm + 20); p && p < LoadBE32(sm + 24); p += 4)
            rooms.push_back(LoadBE32(p));
        for (uint32_t room : rooms)
            for (uint32_t p = LoadBE32(room + 344); p && p < LoadBE32(room + 348); p += 4)
                if (uint32_t actor = LoadBE32(p); actor && LoadBE32(actor) == CACTOR_VTABLE)
                    out.push_back(actor);
        return out;
    }

    // The actor's damageable behaviour, if AdjustHitpoints has seen it (and it is still that actor's).
    uint32_t Damageable(Net& n, uint32_t actor)
    {
        auto it = n.damageables.find(actor);
        if (it == n.damageables.end())
            return 0;
        uint32_t d = it->second;
        if (LoadBE32(d + BEHAVIOUR_ACTOR) != actor || !GuestPointer(LoadBE32(d + DAMAGEABLE_HITPOINTS)))
        {
            n.damageables.erase(it);
            return 0;
        }
        return d;
    }

    // An actor's damageable before it has taken a hit here (a player's, or a plant only the host's hits broke):
    // one of the pointers of the actor's behaviour controller (actor +0x1C, what Lua calls
    // m_BehaviourController.m_DamageableBehaviour), known by its vtable and its actor (+28).
    uint32_t FindDamageable(Net& n, uint32_t actor)
    {
        if (uint32_t d = Damageable(n, actor))
            return d;
        uint32_t controller = GuestPointer(actor) ? LoadBE32(actor + 0x1C) : 0;
        if (!GuestPointer(controller))
            return 0;
        for (uint32_t o = 0; o < 0x400; o += 4)
            if (uint32_t d = LoadBE32(controller + o); GuestPointer(d) && LoadBE32(d) == DAMAGEABLE_VTABLE &&
                                                      LoadBE32(d + BEHAVIOUR_ACTOR) == actor &&
                                                      GuestPointer(LoadBE32(d + DAMAGEABLE_HITPOINTS)))
            {
                n.damageables[actor] = d;
                return d;
            }
        return 0;
    }

    // A titan's stun meter, among its behaviour controller's pointers like the damageable.
    uint32_t FindJacking(Net& n, uint32_t actor)
    {
        uint32_t controller = GuestPointer(actor) ? LoadBE32(actor + 0x1C) : 0;
        if (!GuestPointer(controller))
            return 0;
        auto valid = [&](uint32_t j) {
            return GuestPointer(j) && LoadBE32(j) == JACKING_VTABLE && LoadBE32(j + BEHAVIOUR_ACTOR) == actor &&
                   GuestPointer(LoadBE32(j + JACKING_STAMINA)) && GuestPointer(LoadBE32(j + JACKING_MAX));
        };
        // Only a meter found is kept: the game reuses an actor's address, and a titan can come where none had one.
        if (auto it = n.jackings.find(actor); it != n.jackings.end() && valid(it->second))
            return it->second;
        uint32_t found = 0;
        for (uint32_t o = 0; o < 0x400 && !found; o += 4)
            if (uint32_t j = LoadBE32(controller + o); valid(j))
                found = j;
        if (found)
            n.jackings[actor] = found;
        return found;
    }

    // This machine's player hit that actor just now.
    bool OwnHit(Net& n, uint32_t actor)
    {
        auto it = n.lastHit.find(actor);
        return it != n.lastHit.end() && it->second.player == 0 && mp::NowMs() - it->second.at < OWN_HIT_MS;
    }

    // The host's stun meter on this machine's titan, through the game's own change of it (sub_8211FD78), so
    // it falls stunned as from hits, and rises to the host's where this machine is lower (not over its own hit, which
    // the host has not seen yet). State 2 (stunned here) is left to the game: it is not forced to end.
    void ApplyStun(PPCContext& ctx, uint8_t* base, Net& n, uint32_t actor, float stun)
    {
        uint32_t jacking = stun < 0 ? 0 : FindJacking(n, actor);
        if (!jacking || LoadBE32(jacking + JACKING_STATE) == 2)
            return;
        float local = LoadF(LoadBE32(jacking + JACKING_STAMINA));
        float wanted = stun * LoadF(LoadBE32(jacking + JACKING_MAX));
        bool lower = local - wanted > 0.01f;
        bool raise = wanted - local > 0.01f;
        if (raise)
        {
            uint64_t name = NameOf(actor);
            auto predicted = n.predictedUntil.find(name);
            bool own = OwnHit(n, actor) || (predicted != n.predictedUntil.end() && mp::NowMs() < predicted->second);
            raise = !own;
        }
        if (!lower && !raise)
            return;
        uint32_t stateBefore = LoadBE32(jacking + JACKING_STATE);
        PPCContext call = ctx;
        call.r3.u64 = jacking;
        call.f1.f64 = double(wanted) - local;
        n.applyingStun = true;
        sub_8211FD78(call, base);
        n.applyingStun = false;
        if (mp::Trace())
            Log("[mp] client: %08X stun meter %.1f -> %.1f (host %.2f), state %u -> %u", actor, local, wanted, stun,
                stateBefore, LoadBE32(jacking + JACKING_STATE));
    }

    constexpr uint64_t BROKEN_HOLD_MS = 1500, ZERO_WAIT_MS = 400;
    // A client's own hit: the host's higher hitpoints (its echo of before the hit) are held back for this long. It is
    // the measured round trip to the host plus PREDICTED_PAD_MS, within [PREDICTED_MIN_MS, PREDICTED_MS] (the
    // lobby's ping, 0.5 s; PREDICTED_FALLBACK_MS when there is none yet).
    constexpr uint64_t PREDICTED_MS = 700, PREDICTED_MIN_MS = 150, PREDICTED_PAD_MS = 100, PREDICTED_FALLBACK_MS = 250;
    uint64_t PredictWindowMs()
    {
        uint32_t rtt = 0;
        for (const mp::lobby::Player& p : mp::lobby::Players())
            if (p.me)
                rtt = p.pingMs;
        if (!rtt)
            return PREDICTED_FALLBACK_MS;
        return std::clamp<uint64_t>(uint64_t(rtt) + PREDICTED_PAD_MS, PREDICTED_MIN_MS, PREDICTED_MS);
    }

    // A hit that came from another machine, the way the game's hit handler ends one (ApplyEnemyHit,
    // sub_82113470): the hitpoints, then at 0 the damage result (kind 4) to the actor. A breakable takes it as
    // its next stage (BreakableBase, sub_8214FF10: the stump of a small mojo plant; a big one only drops mojo,
    // its hitpoints back at 1); the hitpoints alone left at 0 broke a big plant whole, like a titan's hit.
    void LandHit(PPCContext& ctx, uint8_t* base, uint32_t damageable, double delta, uint32_t damager)
    {
        PPCContext call = ctx;
        call.r3.u64 = damageable;
        call.r5.u64 = damager;
        call.f1.f64 = delta;
        sub_82110448(call, base);
        uint32_t actor = LoadBE32(damageable + BEHAVIOUR_ACTOR);
        static uint32_t message = GuestAlloc(128);
        if (!message || !GuestPointer(actor) || LoadF(LoadBE32(damageable + DAMAGEABLE_HITPOINTS)) > 0)
            return;
        call = ctx;
        call.r3.u64 = message;
        call.r4.u64 = 4;
        call.r5.u64 = actor;
        call.r6.u64 = 0;
        sub_82093BE0(call, base);
        call = ctx;
        call.r3.u64 = actor;
        call.r4.u64 = message;
        sub_82090268(call, base);
        call = ctx;
        call.r3.u64 = message;
        sub_82093C48(call, base);
    }

    // Moves an actor through its physics only: a CActionTeleport (message type 40) to the physics behaviour's
    // own handler (sub_82145358: the body, the transform, the stream manager). Writing the transform is not
    // enough: the physics keeps its own position and puts it back every frame.
    bool TeleportPhysics(PPCContext& ctx, uint8_t* base, uint32_t physics, float x, float y, float z)
    {
        uint32_t actor = GuestPointer(physics) ? LoadBE32(physics + 96) : 0;
        if (!GuestPointer(actor))
            return false;
        static uint32_t message = GuestAlloc(128), vector = GuestAlloc(16);
        if (!message || !vector)
            return false;
        StoreF(vector, x);
        StoreF(vector + 4, y);
        StoreF(vector + 8, z);
        StoreF(vector + 12, 1.0f);
        PPCContext call = ctx;
        call.r3.u64 = message;
        call.r4.u64 = vector;
        call.r5.u64 = 0;
        sub_820972D0(call, base);
        call = ctx;
        call.r3.u64 = physics;
        call.r4.u64 = actor;
        call.r5.u64 = message;
        sub_82145358(call, base);
        call = ctx;
        call.r3.u64 = message;
        sub_82097348(call, base);
        return true;
    }

    // A character's physics behaviour (CPhysicsBehaviour, vtable 0x8201563C, its actor at +96): one of the
    // pointers of the actor's behaviour controller (Lua m_BehaviourController.m_PhysicsBehaviour).
    uint32_t FindPhysics(Net& n, uint32_t actor)
    {
        auto it = n.physics.find(actor);
        if (it != n.physics.end() && LoadBE32(it->second) == PHYSICS_VTABLE && LoadBE32(it->second + 96) == actor)
            return it->second;
        uint32_t controller = GuestPointer(actor) ? LoadBE32(actor + 0x1C) : 0;
        if (!GuestPointer(controller))
            return 0;
        for (uint32_t o = 0; o < 0x400; o += 4)
            if (uint32_t p = LoadBE32(controller + o); GuestPointer(p) && LoadBE32(p) == PHYSICS_VTABLE && LoadBE32(p + 96) == actor)
            {
                n.physics[actor] = p;
                return p;
            }
        return 0;
    }

    // The host's hitpoints for an actor it mirrors: its hits (and the deaths they bring) land here too.
    void ApplyHitpoints(PPCContext& ctx, uint8_t* base, Net& n, uint32_t actor, const Record& r, uint64_t name, bool player = false)
    {
        uint32_t damageable = r.hitpoints < 0 ? 0 : FindDamageable(n, actor);
        if (!damageable)
            return;
        float local = LoadF(LoadBE32(damageable + DAMAGEABLE_HITPOINTS)), wanted = r.hitpoints;
        if (player)
        {
            uint32_t max = LoadBE32(damageable + 68);
            if (!GuestPointer(max) || LoadF(max) <= 0)
                return;
            wanted = std::min(r.hitpoints, 1.0f) * LoadF(max);
        }
        if (local < 0 || std::abs(local - wanted) <= 0.01f)
            return;
        // This machine's own hit: a higher host value is still the one from before it (ignored for the window). A lower
        // one is the host having our hit or more, so it lands at once, death included.
        if (!player && wanted > local)
            if (auto it = n.predictedUntil.find(name); it != n.predictedUntil.end() && mp::NowMs() < it->second)
                return;
        if (!player && wanted <= 0)
        {
            // The host's STAGE packet lands it first; the records' 0 only when that packet was lost (seen
            // for ZERO_WAIT_MS with no stage landed).
            uint64_t now = mp::NowMs(), &since = n.zeroSince[name];
            if (!since || now - since > BROKEN_HOLD_MS)
                since = now;
            uint64_t& at = n.brokenAt[name];
            if ((at && now - at < 2500) || now - since < ZERO_WAIT_MS)
                return;
            at = now;
        }
        n.applyingHitpoints = true;
        if (player)
        {
            PPCContext call = ctx;
            call.r3.u64 = damageable;
            call.r5.u64 = 0;
            call.f1.f64 = double(wanted) - local;
            sub_82110448(call, base);
        }
        else
            LandHit(ctx, base, damageable, double(wanted) - local, PlayerActor(LocalIndex(n.slot, 0)));
        n.applyingHitpoints = false;
        n.hitpointsApplied++;
        if (mp::Trace())
            Log("[mp] client: %08X hitpoints %.1f -> %.1f (host)", uint32_t(name), local, wanted);
    }

    // A player's own physics keeps its position and puts the transform back every frame: a player is
    // moved through the physics. CPhysicsBehaviour::Teleport (sub_82142338, what the scripts use) sends
    // a CActionTeleport (message type 40) to the whole actor, and the Crash takes the other player
    // along; here the message goes to the physics' own handler only (sub_82145358: the body, the
    // transform, the stream manager), so only this player moves. The physics behaviour is the player's
    // Crash (0x8249D778[index]) +0xDC; its +96 is the actor.
    bool TeleportPlayer(PPCContext& ctx, uint8_t* base, uint32_t actor, float x, float y, float z)
    {
        std::vector<uint32_t> crashes = mp::ExtraCrashes();
        crashes.push_back(LoadBE32(CRASH_TABLE));
        crashes.push_back(LoadBE32(CRASH_TABLE + 4));
        for (uint32_t crash : crashes)
            if (uint32_t physics = GuestPointer(crash) ? LoadBE32(crash + 0xDC) : 0; GuestPointer(physics) && LoadBE32(physics + 96) == actor)
                return mp::TeleportCrash(ctx, base, crash, x, y, z);
        return false;
    }

    // Trace: both players' positions.
    void TracePlayers(const char* role, uint64_t now)
    {
        char line[900];
        int k = snprintf(line, sizeof(line), "[mp] anim %s t=%llu", role, (unsigned long long)now);
        {
            uint32_t render = LoadBE32(0x824A7A24 + 28 + 4 * 12);
            uint32_t camera = render ? LoadBE32(render + 356) : 0;
            if (camera)
                k += snprintf(line + k, sizeof(line) - k, " cam (%.1f, %.1f, %.1f)", LoadF(camera + 216), LoadF(camera + 220),
                              LoadF(camera + 224));
        }
        for (uint32_t i = 0; i < mp::MAX_PLAYERS && k < int(sizeof(line)) - 100; ++i)
        {
            uint32_t actor = PlayerActor(i);
            uint32_t xf = actor ? LoadBE32(actor + 44) : 0;
            if (!GuestPointer(xf))
                continue;
            uint32_t crash = mp::PlayerCrash(i);
            k += snprintf(line + k, sizeof(line) - k, " | P%u (%.1f, %.1f, %.1f) co-op %u hp %.0f (host %.2f)", i + 1, LoadF(xf + 48),
                          LoadF(xf + 52), LoadF(xf + 56), GuestPointer(crash) ? LoadBE32(crash + 300) : 9,
                          mp::PlayerHitpoints(i), N().recordHitpoints[i]);
        }
        Log("%s", line);
    }

    // The jacked palette pointers FixLooks replaced (by drawable: its field and the original value). The
    // drawable releases both of its palettes when it goes: with a replaced one the normal palette was
    // released twice and a level's unload crashed (_purecall in ~CCharacterObject, online, 3 players).
    // Put back by the ~CCharacterObject hook below (CActor::PrepareForDelete deletes the drawable
    // before ~Crash runs).
    std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>>& ReplacedPalettes()
    {
        static std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> replaced;
        return replaced;
    }

    // Each player keeps its colour on every machine. The game draws player 1 with the Crash template's
    // normal palette and player 2 with its jacked one ("Crash_Player2.bmp"): the character drawable
    // (CCharacterObject: Crash +0xE0 is the CCharacterRenderBehaviour, its +92 the drawable) copies the
    // normal palette of its variant (+4548; palettes at +4516 normal / +4532 jacked) into its base
    // (+348, sub_8222C2D8) at setup, and blends it every frame toward the jacked one by +0x15D0
    // (sub_822212C0; player 2's stays at the jacked end) into the palette it draws with (+0x11C8, 256
    // ARGB words). Here each player's colour is its slot's (mp_colors.h: the lobby's roster, or the
    // defaults), fixed (base and blend target the same): white = the jacked palette (pale), the others
    // the normal one, recoloured after every blend (mp_colors.cpp) unless orange. Done once per
    // drawable (a new level makes new ones) and again when the slot's colour changes (the host's
    // lobby at the HUB). Also for the local prototype with more than 2 players (CRASH_MP_PLAYERS).
    void FixLooks(PPCContext& ctx, uint8_t* base, Net& n, uint32_t players)
    {
        for (uint32_t i = 0; i < players; ++i)
        {
            uint32_t crash = mp::PlayerCrash(i);
            uint32_t render = crash ? LoadBE32(crash + 0xE0) : 0;
            uint32_t d = GuestPointer(render) && LoadBE32(render) == 0x82015BC4 ? LoadBE32(render + 92) : 0;
            uint32_t slot = SlotOf(n.slot, i), colour = mp::colors::ForSlot(slot);
            if (!GuestPointer(d) || !mp::PlayerOnFoot(i) || (d == n.lookDone[i] && mp::colors::PaintedWith(d) == int(colour)))
                continue;
            uint32_t variant = LoadBE32(d + 4548) & 3, field = d + 4532 + variant * 4;
            uint32_t normal = LoadBE32(d + 4516 + variant * 4), jacked = LoadBE32(field);
            auto& replaced = ReplacedPalettes();
            if (auto it = replaced.find(d); it != replaced.end())
                jacked = it->second.second;  // painted before: its own jacked palette
            if (!GuestPointer(normal) || !GuestPointer(jacked))
                continue;
            uint32_t look = mp::colors::UsesJacked(colour) ? jacked : normal;
            PPCContext call = ctx;
            call.r3.u64 = d + 348;
            call.r4.u64 = look + 16;
            sub_8222C2D8(call, base);
            if (look != jacked)
                replaced[d] = { field, jacked };
            else
                replaced.erase(d);
            StoreBE32(field, look);
            n.lookDone[i] = d;
            mp::colors::Paint(d, colour);
            Log("[mp] player %u (slot %u): %s", i + 1, slot + 1, mp::colors::Get(colour).id);
        }
    }

    // The players of a session (the lobby's roster) who are gone from it: their Crashes go out of the
    // level (RemovePlayer). Not for a session without a lobby (CRASH_MP_ROLE tests: no roster).
    mp::events::Stream& Events(uint32_t slot);

    void DepartedPlayers(PPCContext& ctx, uint8_t* base, Net& n)
    {
        mp::lobby::State state = mp::lobby::GetState();
        if (state != mp::lobby::State::Hosting && state != mp::lobby::State::Joined)
            return;
        std::vector<mp::lobby::Player> roster = mp::lobby::Players();
        if (roster.empty())
            return;
        for (uint32_t i = 1; i < n.players && i < mp::MAX_PLAYERS; ++i)
        {
            uint32_t slot = SlotOf(n.slot, i);
            if (std::none_of(roster.begin(), roster.end(), [slot](const mp::lobby::Player& p) { return p.slot == slot; }))
            {
                mp::RemovePlayer(ctx, base, i);
                if (slot < 32 && !(n.gone & (1u << slot)))
                {
                    n.gone |= 1u << slot;  // nothing more to send to it
                    n.playedHere[slot] = false;
                    mp::drops::PlayerLeft(slot);
                    // Its pending pickups go too: the host would bring the item to a player who is not there (cases 11, 12).
                    std::erase_if(n.pickups, [slot](const Net::Pickup& p) { return p.slot == slot; });
                    if (n.role == Role::Host)
                    {
                        mp::objectives::PlayerLeft(slot);
                        Events(slot).Reset();
                    }
                    mp::actions::PlayerLeft(slot);
                    // Whoever takes this seat counts its packets from 1 again.
                    std::lock_guard<std::mutex> lock(n.padMutex);
                    n.padSequence[slot] = 0;
                    // And its link starts from sequence 1 too: the old client's numbers would drop the new one's.
                    mp::hybrid::Peer(slot).channel = mp::channel::Peer{};
                    n.hitsDone[slot].clear();
                    n.remotePad[slot] = {};
                    n.remoteInPlay[slot] = n.riding[slot] = false;
                    n.remotePosAt[slot] = 0;
                    mp::follow::Drop(mp::follow::WalkerKey(slot));
                    mp::follow::Drop(mp::follow::RiderKey(slot));
                }
            }
            else
            {
                mp::RestorePlayer(ctx, base, i);
                // Only the host holds a rejoined player back until it plays (GatePlayers); a client shows it at once.
                if (n.role != Role::Host)
                    mp::SetPlayerPresent(ctx, base, i, true);
                if (slot < 32)
                    n.gone &= ~(1u << slot);
            }
        }
    }

    // Trace: the actors spawned after the level came up (the objectives' enemies), name, controller
    // (actor +0x1C) and position.
    void TraceEnemies(const char* role, uint64_t now)
    {
        static std::unordered_map<uint32_t, bool> initial;
        std::vector<uint32_t> actors = Actors();
        if (initial.empty())
        {
            for (uint32_t actor : actors)
                initial[actor] = true;
            return;
        }
        char line[512];
        int k = snprintf(line, sizeof(line), "[mp] enemies %s t=%llu", role, (unsigned long long)now);
        int count = 0;
        for (uint32_t actor : actors)
        {
            uint32_t xf = LoadBE32(actor + 44);
            if (initial.count(actor) || !GuestPointer(xf))
                continue;
            if (++count <= 6 && k < int(sizeof(line)) - 60)
            {
                uint32_t damageable = Damageable(N(), actor);
                k += snprintf(line + k, sizeof(line) - k, " | %08X vt %08X (%.1f, %.1f, %.1f) hp %.1f", LoadBE32(actor + 12),
                              LoadBE32(LoadBE32(actor + 0x1C)), LoadF(xf + 48), LoadF(xf + 52), LoadF(xf + 56),
                              damageable ? LoadF(LoadBE32(damageable + DAMAGEABLE_HITPOINTS)) : -1.0f);
            }
        }
        if (count)
            Log("%s (%d)", line, count);
    }

    bool Read(PPCContext& ctx, uint8_t* base, uint32_t actor, Record& r)
    {
        uint32_t xform = LoadBE32(actor + 44);
        if (!GuestPointer(xform))
            return false;
        r.name = NameOf(actor);
        for (int row = 0; row < 4; ++row)
            for (int c = 0; c < 3; ++c)
                r.m[row * 3 + c] = LoadF(xform + row * 16 + c * 4);
        uint32_t damageable = Damageable(N(), actor);
        r.hitpoints = damageable ? LoadF(LoadBE32(damageable + DAMAGEABLE_HITPOINTS)) : -1.0f;
        if (auto broken = N().brokenUntil.find(r.name); broken != N().brokenUntil.end() && mp::NowMs() < broken->second)
            r.hitpoints = 0.0f;
        r.stun = -1.0f;
        if (uint32_t jacking = FindJacking(N(), actor))
        {
            uint32_t state = LoadBE32(jacking + JACKING_STATE);
            float max = LoadF(LoadBE32(jacking + JACKING_MAX));
            if (state == 2)
                r.stun = 0.0f;
            else if ((state == 0 || state == 1) && max > 0)  // 1: recovering, its meter rises as the host's does
                r.stun = std::max(LoadF(LoadBE32(jacking + JACKING_STAMINA)) / max, 0.001f);
        }
        r.flags = 0;
        r.node = {};
        if (IsCharacter(actor))
            mp::actions::NodeOf(actor, r.node);
        for (uint32_t player : mp::PlayerActors())
            if (player == actor)
                r.flags |= 1;
        for (uint32_t i = 0; i < mp::MAX_PLAYERS; ++i)
            if (mp::PlayerCrash(i) && PlayerActor(i) == actor)
            {
                if (!mp::PlayerOnFoot(i))
                    r.flags |= 2;
                // A player's hitpoints go as a fraction of its maximum (machines may have different ones).
                float max = mp::PlayerMaxHitpoints(i), hp = mp::PlayerHitpoints(i);
                r.hitpoints = max > 0 && hp >= 0 ? hp / max : -1.0f;
            }
        return true;
    }

    bool Changed(const Record& a, const Record& b)
    {
        for (int i = 0; i < 12; ++i)
            if (std::abs(a.m[i] - b.m[i]) > 1e-3f)
                return true;
        return a.hitpoints != b.hitpoints || a.stun != b.stun || a.flags != b.flags || a.node.sequence != b.node.sequence;
    }

    void Put32(std::vector<uint8_t>& out, uint32_t v)
    {
        for (int i = 3; i >= 0; --i)
            out.push_back(uint8_t(v >> (i * 8)));
    }

    uint32_t Get32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }

    // The host sends to every client, a client to the host; `except` is a slot left out.
    void SendToSlot(Net& n, uint32_t slot, const uint8_t* data, size_t size)
    {
        if (n.role == Role::Client)
        {
            sendto(n.sock, reinterpret_cast<const char*>(data), int(size), 0, reinterpret_cast<const sockaddr*>(&n.peer),
                   sizeof(n.peer));
            return;
        }
        if (slot == 0 || slot >= mp::MAX_PLAYERS)
            return;
        sockaddr_in to;
        {
            std::lock_guard<std::mutex> lock(n.padMutex);
            to = n.clients[slot];
        }
        sendto(n.sock, reinterpret_cast<const char*>(data), int(size), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
    }

    void SendToPeers(Net& n, const uint8_t* data, size_t size, uint32_t except = ~0u)
    {
        if (n.role == Role::Client)
        {
            SendToSlot(n, 0, data, size);
            return;
        }
        for (uint32_t k = 1; k < n.players; ++k)
            if (k != except)
                SendToSlot(n, k, data, size);
    }

    uint32_t StatsManager(PPCContext& ctx, uint8_t* base)
    {
        PPCContext call = ctx;
        sub_821FB4F0(call, base);
        call.r4.u64 = STATS_MANAGER;
        sub_821FA440(call, base);
        return GuestPointer(call.r3.u32) ? call.r3.u32 : 0;
    }

    // The mojo count is the host's. The host says its total when it changes (at most every MOJO_SAY_MS) and every
    // MOJO_TOTAL_MS. A client sets its total to it: up through the game's own increment (its unlocks run), down by
    // writing the stat. Until the first total of the level came from the host the client counts as it always did.
    void ApplyMojo(PPCContext& ctx, uint8_t* base, Net& n)
    {
        if (n.role == Role::None || !mp::InLevel())
            return;
        uint64_t now = mp::NowMs();
        uint32_t stats = StatsManager(ctx, base);
        if (!stats)
            return;
        uint32_t total[2];
        for (int i = 0; i < 2; ++i)
            total[i] = LoadBE32(stats + 4 * (114 + SHARED_STATS[i]));
        if (n.role == Role::Host)
        {
            bool changed = total[0] != n.mojoSent[0] || total[1] != n.mojoSent[1];
            if ((changed && now - n.mojoTotalAt >= MOJO_SAY_MS) || now - n.mojoTotalAt >= MOJO_TOTAL_MS)
            {
                n.mojoTotalAt = now;
                uint8_t data[8];
                for (int i = 0; i < 2; ++i)
                {
                    n.mojoSent[i] = total[i];
                    Put32(data + 4 * i, total[i]);
                }
                for (uint32_t k = 1; k < n.players && k < mp::MAX_PLAYERS; ++k)
                    mp::net::SendEvent(k, EVENT_MOJO_TOTAL, data, sizeof(data));
            }
            return;
        }
        if (!n.hostMojoKnown)
            return;
        for (int i = 0; i < 2; ++i)
        {
            if (n.hostMojo[i] == total[i])
                continue;
            if (n.hostMojo[i] > total[i])
            {
                PPCContext call = ctx;
                call.r3.u64 = stats;
                call.r4.u64 = SHARED_STATS[i];
                call.r5.u64 = n.hostMojo[i] - total[i];
                __imp__sub_82248F88(call, base);
            }
            else
                StoreBE32(stats + 4 * (114 + SHARED_STATS[i]), n.hostMojo[i]);
            if (mp::Trace())
                Log("[mp][mojo] stat %u: %u -> %u (host)", SHARED_STATS[i], total[i], n.hostMojo[i]);
        }
    }

    void ReceiveGone(Net& n, const uint8_t* data, size_t size)
    {
        if (n.role != Role::Client || size < 12)
            return;
        uint64_t name = (uint64_t(Get32(data)) << 32) | Get32(data + 4);
        // The host's clock when it sent this, and this machine's when it came: records the host sent before that
        // clock are the actor that is gone (ReceiveRecords). Its death here is the host's now, not ours.
        n.goneAt[name] = { Get32(data + 8), mp::NowMs() };
        n.diedHere.erase(name);
        mp::follow::Drop(name);
        mp::drops::Gone(name);
        for (uint32_t actor : Actors())
            if (NameOf(actor) == name)
            {
                uint32_t controller = LoadBE32(actor + 0x1C);
                if (GuestPointer(controller) && LoadBE32(controller) == COLLECTABLE_VTABLE)
                {
                    // Gone at once. Only this machine's player collects here (mp_drops.cpp), and its flight is over
                    // before the host could take the same item for it: one still flying was won by someone else.
                    if (mp::drops::Enabled())
                    {
                        n.absentFor[name] = REMOVE_AFTER;
                        n.pendingRemove.push_back(name);
                    }
                    return;
                }
                uint32_t d = FindDamageable(n, actor);
                if (!d || LoadF(LoadBE32(d + DAMAGEABLE_HITPOINTS)) > 0)
                    return;  // still up here: the digests see to it
                n.absentFor[name] = REMOVE_AFTER;
                n.pendingRemove.push_back(name);
                return;
            }
    }

    void ReceivePickup(Net& n, uint32_t slot, const uint8_t* data, size_t size)
    {
        if (n.role != Role::Host || size < 8 || n.pickups.size() >= 256)
            return;
        uint64_t name = (uint64_t(Get32(data)) << 32) | Get32(data + 4), now = mp::NowMs();
        n.pickups.push_back({ name, now + PICKUP_WAIT_MS, now + PICKUP_FOR_MS, slot });
    }

    // An item goes to the place `at` (a player's transform), half a unit above it: through its physics, else its transform.
    void MoveOnto(PPCContext& ctx, uint8_t* base, Net& n, uint32_t actor, uint32_t at)
    {
        float x = LoadF(at + 48), y = LoadF(at + 52) + 0.5f, z = LoadF(at + 56);
        if (uint32_t physics = FindPhysics(n, actor))
            TeleportPhysics(ctx, base, physics, x, y, z);
        else if (uint32_t xf = LoadBE32(actor + 44); GuestPointer(xf))
        {
            StoreF(xf + 48, x);
            StoreF(xf + 52, y);
            StoreF(xf + 56, z);
        }
    }

    // Host: an item a client's player took and this machine's copy of that player did not is brought to it, so the
    // game gives it to that player here too (the objectives that count it are this machine's).
    void ApplyPickups(PPCContext& ctx, uint8_t* base, Net& n)
    {
        if (n.pickups.empty())
            return;
        uint64_t now = mp::NowMs();
        std::erase_if(n.pickups, [&](Net::Pickup& p) {
            if (now < p.due)
                return false;
            uint32_t found = 0;
            for (uint32_t actor : Actors())
                if (NameOf(actor) == p.name)
                {
                    found = actor;
                    break;
                }
            uint32_t player = PlayerActor(LocalIndex(n.slot, p.slot));
            uint32_t at = player ? LoadBE32(player + 44) : 0;
            if (!found || !GuestPointer(at) || now > p.until)
            {
                if (mp::Trace())
                    Log("[mp][pickup] %016llX of player %u: %s", (unsigned long long)p.name, p.slot + 1,
                        !found ? "taken" : "still here, given up");
                return true;
            }
            MoveOnto(ctx, base, n, found, at);
            if (mp::Trace())
                Log("[mp][pickup] %016llX brought to player %u", (unsigned long long)p.name, p.slot + 1);
            p.due = now + PICKUP_RETRY_MS;
            return false;
        });
    }

    // The reliable game events, one stream per peer (a client has only the host's, slot 0).
    mp::events::Stream& Events(uint32_t slot)
    {
        static mp::events::Stream streams[mp::MAX_PLAYERS];
        return streams[slot];
    }

    mp::powerup::Route PowerupRoute(const Net& n)
    {
        mp::powerup::Route r;
        r.mySlot = n.slot;
        r.players = n.players;
        r.host = n.role == Role::Host;
        return r;
    }

    bool ReceiveEvents(Net& n, const uint8_t* buffer, int got, const sockaddr_in& from)
    {
        if (!mp::events::IsPacket(buffer, size_t(got)))
            return false;
        uint32_t slot = mp::events::SenderSlot(buffer, size_t(got));
        if (slot >= mp::MAX_PLAYERS || slot >= n.players || slot == n.slot || (n.role == Role::Client && slot != 0))
            return true;
        if (n.role == Role::Host)
        {
            std::lock_guard<std::mutex> lock(n.padMutex);
            if (n.lobbyClient[slot] && !n.useRelay && !SameAddress(from, n.clients[slot]))
                return true;  // not that player's machine
        }
        Events(slot).Receive(buffer, size_t(got), [&n, slot](uint8_t type, const uint8_t* data, size_t size) {
            if (type == EVENT_PICKUP)
                ReceivePickup(n, slot, data, size);
            else if (type == EVENT_GONE)
                ReceiveGone(n, data, size);
            else if (type == mp::drops::EVENT_DROP && n.role == Role::Client)
                mp::drops::Receive(data, size);
            else if (type == mp::drops::EVENT_DROP_STATE && n.role == Role::Client)
                mp::drops::ReceiveState(data, size);
            else if (type == mp::movers::EVENT_MOVERS && n.role == Role::Client)
                mp::movers::Receive(data, size);
            else if (type == mp::drops::EVENT_CLAIM)
            {
                if (n.role == Role::Host)
                    mp::drops::ReceiveClaim(slot, data, size);
            }
            else if (type == mp::drops::EVENT_TAKEN)
            {
                if (n.role == Role::Client)
                    mp::drops::ReceiveTaken(data, size);
            }
            else if ((type == EVENT_STUN && size >= 12) || (type == EVENT_REACT && size >= 20))
            {
                Net::Reaction r;
                r.name = (uint64_t(Get32(data)) << 32) | Get32(data + 4);
                if (type == EVENT_STUN)
                {
                    uint32_t bits = Get32(data + 8);
                    memcpy(&r.stun, &bits, 4);
                }
                else
                    r.node = { 1, Get32(data + 8) >> 16, Get32(data + 8) & 0xFFFF, Get32(data + 12), Get32(data + 16) };
                if (n.role == Role::Host && n.reactions.size() < 256 && std::isfinite(r.stun))
                    n.reactions.push_back(r);
            }
            else if (type == EVENT_MOJO)
            {
                // Retired: an old machine's increment is not added (the host's total is the count).
            }
            else if (type == EVENT_MOJO_TOTAL && size >= 8)
            {
                if (n.role == Role::Client && slot == 0)
                {
                    n.hostMojo[0] = Get32(data);
                    n.hostMojo[1] = Get32(data + 4);
                    n.hostMojoKnown = true;
                }
            }
            else if (type == mp::powerup::EVENT_POWERUP)
                mp::powerup::Receive(PowerupRoute(n), slot, data, size);
            else if (type == mp::tether::EVENT_TETHER)
                mp::tether::OnEvent(slot, type, data, size);
            else if (type >= mp::test::EVENT_HELLO)
                mp::test::OnEvent(slot, type, data, size);
            else
                mp::objectives::OnEvent(slot, type, data, size);
        });
        return true;
    }

    void SendEvents(Net& n)
    {
        for (uint32_t slot = 0; slot < n.players && slot < mp::MAX_PLAYERS; ++slot)
            if (n.role == Role::Host ? slot != 0 : slot == 0)
                Events(slot).Tick(mp::NowMs(), uint8_t(n.slot), [&n, slot](const uint8_t* data, size_t size) {
                    SendToSlot(n, slot, data, size);
                });
    }

    // CRASH_MP_TEST_HIT=<ms> (tests): every <ms> this machine's player deals a killing hit to the nearest enemy, the
    // way one of its attacks would, from CRASH_MP_TEST_HIT_AFTER ms (default 15000) after the level is up.
    void TestHit(PPCContext& ctx, uint8_t* base, Net& n)
    {
        static const int every = EnvInt("CRASH_MP_TEST_HIT"), after = EnvInt("CRASH_MP_TEST_HIT_AFTER");
        static uint64_t next = 0;
        if (!every || !mp::InLevel())
            return;
        uint64_t now = mp::NowMs();
        if (!next)
            next = now + (after ? after : 15000);
        if (now < next)
            return;
        next = now + every;
        uint32_t player = PlayerActor(0);
        uint32_t at = player ? LoadBE32(player + 44) : 0;
        if (!GuestPointer(at))
            return;
        uint32_t nearest = 0, damageable = 0;
        float best = 60.0f * 60.0f, hitpoints = 0;
        int fodder = 0, alive = 0;
        for (uint32_t actor : Actors())
        {
            uint32_t controller = LoadBE32(actor + 0x1C), xf = LoadBE32(actor + 44);
            if (!GuestPointer(controller) || LoadBE32(controller) != FODDER_VTABLE || !GuestPointer(xf))
                continue;
            fodder++;
            uint32_t d = FindDamageable(n, actor);
            float hp = d ? LoadF(LoadBE32(d + DAMAGEABLE_HITPOINTS)) : 0.0f;
            if (hp <= 0)
                continue;
            alive++;
            float dx = LoadF(xf + 48) - LoadF(at + 48), dz = LoadF(xf + 56) - LoadF(at + 56);
            if (dx * dx + dz * dz >= best)
                continue;
            best = dx * dx + dz * dz;
            nearest = actor;
            damageable = d;
            hitpoints = hp;
        }
        if (!nearest)
        {
            Log("[mp][test] nothing to hit (enemies here %d, alive %d)", fodder, alive);
            return;
        }
        Log("[mp][test] hit %016llX", (unsigned long long)NameOf(nearest));
        LandHit(ctx, base, damageable, -double(hitpoints), player);
    }

    // A level, as packets carry it, that is not the one up here.
    bool Elsewhere(const Net& n, uint32_t level) { return level && n.level && level != n.level; }

    void Flush(Net& n, std::vector<uint8_t>& packet, uint32_t count)
    {
        if (!count)
            return;
        // The sequence only for what is sent (a client counts the gaps as lost).
        uint32_t sequence = ++n.sequence;
        for (int i = 0; i < 4; ++i)
            packet[4 + i] = uint8_t(sequence >> (24 - 8 * i));
        packet[8] = 0;
        packet[9] = uint8_t(n.level);
        packet[10] = uint8_t(count >> 8);
        packet[11] = uint8_t(count);
        SendToPeers(n, packet.data(), packet.size());
        n.bytes += (packet.size() + 28) * (n.role == Role::Host ? n.players - 1 : 1);  // + IPv4 and UDP headers
        n.packets++;
    }

    // The peer's player pad ("CMI1", sequence, the 12-byte XINPUT_GAMEPAD as its game read it): the
    // client's on the host, the host's player 1 on the client.
    // A player's pad ("CMI2", its slot, sequence, the 12-byte XINPUT_GAMEPAD as its game read it). The
    // host learns the client's address from it and passes it on to the other clients.
    void ReceivePad(Net& n, const uint8_t* buffer, int got, const sockaddr_in& from)
    {
        if (got < 20 + int(sizeof(XINPUT_GAMEPAD)) || Get32(buffer) != INPUT_MAGIC)
            return;
        uint32_t slot = Get32(buffer + 4), sequence = Get32(buffer + 8);
        if (slot >= n.players || slot == n.slot)
            return;
        {
            std::lock_guard<std::mutex> lock(n.padMutex);
            if (n.role == Role::Host && n.lobbyClient[slot] && !n.useRelay && !SameAddress(from, n.clients[slot]))
                return;  // not that player's machine
            if (sequence <= n.padSequence[slot] && n.padSequence[slot] - sequence < 1000)
                return;  // late or duplicated
            n.padSequence[slot] = sequence;
            uint16_t before = n.remotePad[slot].wButtons;
            memcpy(&n.remotePad[slot], buffer + 12, sizeof(XINPUT_GAMEPAD));
            n.remotePress[slot] |= uint16_t(n.remotePad[slot].wButtons & ~before);
            for (int i = 0; i < 2; ++i)
            {
                uint32_t bits = Get32(buffer + 12 + sizeof(XINPUT_GAMEPAD) + i * 4);
                memcpy(&n.remoteForward[slot][i], &bits, 4);
            }
            n.peerLevel[slot] = got >= int(PAD_PACKET) ? (Get32(buffer + 32 + sizeof(XINPUT_GAMEPAD)) >> 8) & 0xFF : 0;
            bool elsewhere = Elsewhere(n, n.peerLevel[slot]);
            if (elsewhere)
            {
                // Its copy here is not driven from a level this machine does not have up.
                n.remotePad[slot] = {};
                n.remoteInPlay[slot] = false;
                n.riding[slot] = false;
            }
            if (got >= int(PAD_PACKET) && !elsewhere)
            {
                for (int i = 0; i < 3; ++i)
                {
                    uint32_t bits = Get32(buffer + 20 + sizeof(XINPUT_GAMEPAD) + i * 4);
                    memcpy(&n.remotePos[slot][i], &bits, 4);
                }
                n.remoteInPlay[slot] = Get32(buffer + 32 + sizeof(XINPUT_GAMEPAD)) & 1;
                n.remotePosAt[slot] = mp::NowMs();
                if (slot == 0 && n.remoteInPlay[0])
                {
                    // On the ground: the same height three pads in a row.
                    const float* p = n.remotePos[0];
                    if (std::abs(p[1] - n.hostSteps[0]) < 0.15f && std::abs(p[1] - n.hostSteps[1]) < 0.3f)
                    {
                        auto apart = [&](const std::array<float, 3>& q) {
                            return (p[0] - q[0]) * (p[0] - q[0]) + (p[1] - q[1]) * (p[1] - q[1]) + (p[2] - q[2]) * (p[2] - q[2]);
                        };
                        if (n.hostTrail.empty() || apart(n.hostTrail.back()) > 1.0f)
                            n.hostTrail.push_back({ p[0], p[1], p[2] });
                        if (n.hostTrail.size() > 8)
                            n.hostTrail.pop_front();
                    }
                    n.hostSteps[1] = n.hostSteps[0], n.hostSteps[0] = p[1];
                }
                n.riding[slot] = got >= int(RIDE_PACKET) && Get32(buffer + 32 + sizeof(XINPUT_GAMEPAD)) & 2;
                if (got >= int(RIDE_PACKET) && mp::follow::Enabled())
                {
                    mp::follow::Pose pose;
                    float m[12];
                    for (int i = 0; i < 12; ++i)
                    {
                        uint32_t bits = Get32(buffer + PAD_PACKET + 4 + i * 4);
                        memcpy(&m[i], &bits, 4);
                    }
                    memcpy(pose.axes, m, sizeof(pose.axes));
                    memcpy(pose.pos, m + 9, sizeof(pose.pos));
                    mp::follow::Drop(n.riding[slot] ? mp::follow::WalkerKey(slot) : mp::follow::RiderKey(slot));
                    mp::follow::Add(n.riding[slot] ? mp::follow::RiderKey(slot) : mp::follow::WalkerKey(slot), slot, Get32(buffer + PAD_PACKET), pose);
                }
            }
            if (mp::Trace() && n.remotePad[slot].wButtons != before)
                Log("[mp] pad in t=%llu slot %u buttons %04X", (unsigned long long)mp::NowMs(), slot + 1,
                    n.remotePad[slot].wButtons);
            n.remotePadAt[slot] = mp::NowMs();
            n.padPackets++;
            if (n.role == Role::Host && !n.useRelay)
                n.clients[slot] = from;
        }
        if (n.role == Role::Host)
            SendToPeers(n, buffer, size_t(got), slot);
    }

    // A client's HIT packet: queued for ApplyHits (once per sequence).
    void ReceiveHit(Net& n, const uint8_t* buffer, int got, const sockaddr_in& from)
    {
        uint32_t slot = Get32(buffer + 4), sequence = Get32(buffer + 8);
        if (got < int(HIT_PACKET) || slot == 0 || slot >= n.players || slot >= mp::MAX_PLAYERS)
            return;
        {
            std::lock_guard<std::mutex> lock(n.padMutex);
            if (n.lobbyClient[slot] && !n.useRelay && !SameAddress(from, n.clients[slot]))
                return;  // not that player's machine
        }
        if (Elsewhere(n, n.peerLevel[slot]))
            return;
        std::deque<uint32_t>& done = n.hitsDone[slot];
        if (std::find(done.begin(), done.end(), sequence) != done.end())
            return;
        done.push_back(sequence);
        if (done.size() > 64)
            done.pop_front();
        Net::Hit hit;
        hit.slot = slot;
        hit.name = (uint64_t(Get32(buffer + 12)) << 32) | Get32(buffer + 16);
        uint32_t bits = Get32(buffer + 20);
        memcpy(&hit.delta, &bits, 4);
        bits = Get32(buffer + 24);
        memcpy(&hit.strength, &bits, 4);
        if (hit.delta < 0 && hit.delta > -1000.0f)
            n.hits.push_back(hit);
    }

    // A player's actions (mp_actions.cpp); the host passes a client's on to the other clients.
    bool ReceiveActions(Net& n, const uint8_t* buffer, int got, const sockaddr_in& from)
    {
        if (got < 12 || Get32(buffer) != mp::actions::MAGIC)
            return false;
        uint32_t slot = Get32(buffer + 4);
        if (slot >= n.players || slot >= mp::MAX_PLAYERS || slot == n.slot)
            return true;
        if (n.role == Role::Host)
        {
            std::lock_guard<std::mutex> lock(n.padMutex);
            if (n.lobbyClient[slot] && !n.useRelay && !SameAddress(from, n.clients[slot]))
                return true;  // not that player's machine
        }
        if (!Elsewhere(n, n.peerLevel[slot]))
            mp::actions::Receive(buffer, size_t(got), n.slot);
        if (n.role == Role::Host)
            SendToPeers(n, buffer, size_t(got), slot);
        return true;
    }

    void HostReceive(Net& n)
    {
        uint8_t buffer[1024];
        for (;;)
        {
            sockaddr_in from{};
            int got = 0;
            if (!PopPacket(n, buffer, sizeof(buffer), got, from))
                break;
            if (mp::hybrid::Enabled() && got >= int(mp::channel::HEADER_SIZE) && Get32(buffer) == mp::channel::PROTOCOL)
            {
                // Header slot is at byte 7 (see mp_channel::Encode). Use it to select per-peer channel state.
                uint8_t peerSlot = buffer[7];
                mp::hybrid::PeerState& ps = mp::hybrid::Peer(peerSlot);
                ps.active = true;
                ps.lastRecvMs = mp::NowMs();
                mp::channel::Header h;
                const uint8_t* payload = nullptr;
                size_t payloadSize = 0;
                if (mp::hybrid::AcceptPacket(ps, buffer, size_t(got), h, payload, payloadSize))
                {
                    if (h.msg == mp::proto::Msg::Input)
                    {
                        uint8_t inSlot = 0; uint32_t inTick = 0;
                        std::vector<mp::proto::InputSample> inputs;
                        if (mp::hybrid::DecodeInputBundle(payload, payloadSize, inSlot, inTick, inputs) && !inputs.empty())
                        {
                            const mp::proto::InputSample& s = inputs.back();
                            uint32_t slot = inSlot ? inSlot : peerSlot;
                            if (slot < n.players && slot != n.slot)
                            {
                                std::lock_guard<std::mutex> lock(n.padMutex);
                                n.remotePress[slot] |= uint16_t(s.buttons & ~n.remotePad[slot].wButtons);
                                n.remotePad[slot].wButtons = s.buttons;
                                n.remotePad[slot].sThumbLX = s.lx;
                                n.remotePad[slot].sThumbLY = s.ly;
                                n.remotePad[slot].sThumbRX = s.rx;
                                n.remotePad[slot].sThumbRY = s.ry;
                                n.remotePadAt[slot] = mp::NowMs();
                                n.padSequence[slot] = inTick;
                                n.padPackets++;
                            }
                            ps.lastInputTick = inTick;
                            ps.metrics.inputsRecv++;
                        }
                    }
                }
                continue;
            }
            if (ReceiveEvents(n, buffer, got, from) || ReceiveActions(n, buffer, got, from))
                continue;
            if (got >= 4 && Get32(buffer) == HIT_MAGIC)
                ReceiveHit(n, buffer, got, from);
            else
                ReceivePad(n, buffer, got, from);
        }
    }

    // The clients' hits, on the host's actors of those names, dealt by those players' copies here.
    void ApplyHits(PPCContext& ctx, uint8_t* base, Net& n)
    {
        if (n.hits.empty() && n.reactions.empty())
            return;
        std::unordered_map<uint64_t, uint32_t> byName;
        for (uint32_t actor : Actors())
            byName[NameOf(actor)] = actor;
        for (const Net::Reaction& r : n.reactions)
        {
            auto it = byName.find(r.name);
            if (it == byName.end())
                continue;
            if (r.node.sequence)
            {
                uint32_t damageable = FindDamageable(n, it->second);
                if (!damageable || LoadF(LoadBE32(damageable + DAMAGEABLE_HITPOINTS)) > 0)
                    mp::actions::React(ctx, base, it->second, r.node);
            }
            else if (uint32_t jacking = FindJacking(n, it->second); jacking && r.stun < 0)
            {
                PPCContext call = ctx;
                call.r3.u64 = jacking;
                call.f1.f64 = r.stun;
                n.applyingStun = true;
                sub_8211FD78(call, base);
                n.applyingStun = false;
            }
        }
        n.reactions.clear();
        for (const Net::Hit& hit : n.hits)
        {
            auto it = byName.find(hit.name);
            uint32_t damageable = it == byName.end() ? 0 : FindDamageable(n, it->second);
            if (!damageable)
            {
                if (mp::Trace())
                    Log("[mp] host: hit from slot %u on %08X: no such actor here", hit.slot + 1, uint32_t(hit.name));
                continue;
            }
            float hitpoints = LoadF(LoadBE32(damageable + DAMAGEABLE_HITPOINTS));
            if (hitpoints <= 0)
                continue;  // already down (another player's hit)
            // A stage further on here (the other players' hits): the hit was strong enough on its machine only
            // (a big mojo plant's last stage needs a titan; a crash's hit landed there broke it whole).
            if (float needs = LoadF(damageable + DAMAGEABLE_STRENGTH); needs > hit.strength + 0.01f)
            {
                if (mp::Trace())
                    Log("[mp] host: hit from slot %u on %08X refused (needs %.0f here, %.0f there)", hit.slot + 1,
                        uint32_t(hit.name), needs, hit.strength);
                continue;
            }
            n.applyingHit = true;
            n.hitSlot = hit.slot;
            LandHit(ctx, base, damageable, double(hit.delta), PlayerActor(LocalIndex(n.slot, hit.slot)));
            n.applyingHit = false;
            n.hitSlot = ~0u;
            n.hitsApplied++;
            if (mp::Trace())
                Log("[mp] host: hit from slot %u on %08X for %.1f (hitpoints %.1f)", hit.slot + 1, uint32_t(hit.name), -hit.delta, hitpoints);
        }
        n.hits.clear();
    }

    // The names Lua gives what is spawned without one (the objectives' pre-spawned pools, accessories, drops,
    // pickups: GenerateObject -> GenerateObjectWithoutGenerator -> CreateGeneratorSpawnName) are the template's
    // and objectManager.nextID, the number of script objects this machine has made so far: not the same on two
    // machines (each loads the other players' skins, their menus differ), so the host's records of them found
    // no actor of that name on a client. Online every machine names them after the template, where it was
    // spawned (rounded to a unit) and how many of those this level has spawned there:
    // "Accessories_cbt_chiratta_scientist_m22_63_382_mp1". The game's own names (a spawn given one) stay. The
    // DO_SpawnEnemy enemies' ids (actor +8) do not come from this name: they are the same either way.
    // Installed before the objectives' first update of each level (the counts start again) and checked
    // again every 2 s (a script that defines the function again). CRASH_MP_SPAWN_NAMES=0 (tests): the game's names.
    uint32_t g_levelSerial = 0;
    bool g_unloading = false;  // between a level's unload and the next load: its deletions are not sent

    void SpawnNames(PPCContext& ctx, uint8_t* base)
    {
        static const bool off = [] {
            const char* e = getenv("CRASH_MP_SPAWN_NAMES");
            return e && !strcmp(e, "0");
        }();
        if (off)
            return;
        static uint32_t serial = ~0u;
        static uint64_t lastCheck = 0;
        uint64_t now = mp::NowMs();
        bool reset = serial != g_levelSerial;
        if (!reset && now - lastCheck < 2000)
            return;
        lastCheck = now;
        std::string code = std::string("local s = mp_spawn or {} mp_spawn = s ") + (reset ? "s.count = {} " : "") +
                           "s.count = s.count or {} s.trace = " + (mp::Trace() ? "true" : "false") + R"lua(
            if GenerateObjectWithoutGenerator ~= s.wrapped then
              local original = GenerateObjectWithoutGenerator
              local function n(v)
                local r = math.floor(v + 0.5)
                if r < 0 then return "m" .. tostring(0 - r) end
                return tostring(r)
              end
              s.name = function(genName, position)
                local key = string.gsub(genName, ":", "_")
                if position then
                  local x, y, z = position.x, position.y, position.z
                  if type(x) == "number" and type(y) == "number" and type(z) == "number" then
                    key = key .. "_" .. n(x) .. "_" .. n(y) .. "_" .. n(z)
                  end
                end
                local c = (s.count[key] or 0) + 1
                s.count[key] = c
                return key .. "_mp" .. tostring(c)
              end
              s.wrapped = function(genName, spawner, parent, spawnName, position, rotation, scale)
                if (not spawnName or spawnName == 0 or spawnName == "") and type(genName) == "string" then
                  local ok, name = pcall(s.name, genName, position)
                  if ok and name then
                    spawnName = name
                    if s.trace then
                      local function d(o)
                        if o and type(o) == "userdata" and o.GetName then return tostring(o:GetName()) end
                        return tostring(o)
                      end
                      devprint("[mp] spawned as " .. name .. " by " .. d(spawner) .. " in " .. d(parent))
                    end
                  end
                end
                return original(genName, spawner, parent, spawnName, position, rotation, scale)
              end
              GenerateObjectWithoutGenerator = s.wrapped
              if s.trace then devprint("[mp] spawn names installed") end
            end)lua";
        std::string error;
        serial = g_levelSerial;
        if (!dev::RunLua(ctx, base, code.c_str(), "mp_spawn_names", &error) && reset)
            Log("[mp] spawn names: %s", error.c_str());
    }

    // Tests: CRASH_MP_TELEPORT=x,y,z puts both of the host's players there (P2 2 units along x), once,
    // 2 s after both are on foot.
    void HostTestTeleport(PPCContext& ctx, uint8_t* base)
    {
        static float target[3];
        static int state = [] {
            const char* at = getenv("CRASH_MP_TELEPORT");
            return at && sscanf(at, "%f,%f,%f", &target[0], &target[1], &target[2]) == 3 ? 1 : 0;
        }();
        static uint64_t since;
        if (state != 1)
            return;
        uint32_t c1 = LoadBE32(CRASH_TABLE), c2 = LoadBE32(CRASH_TABLE + 4);
        if (!GuestPointer(c1) || !GuestPointer(c2) || LoadBE32(c1 + 300) != 2 || LoadBE32(c2 + 300) != 2)
            return;
        if (!since)
            since = mp::NowMs();
        if (mp::NowMs() - since < 2000)
            return;
        state = 2;
        uint32_t p1 = LoadBE32(GAME_DATABASE + 16), p2 = LoadBE32(GAME_DATABASE + 20);
        bool moved = TeleportPlayer(ctx, base, p1, target[0], target[1], target[2])
                     && TeleportPlayer(ctx, base, p2, target[0] + 2, target[1], target[2]);
        Log("[mp] test teleport of both players to (%.1f, %.1f, %.1f): %s", target[0], target[1], target[2],
            moved ? "done" : "no physics");
    }

    static void HybridSendPlayerSnapshot(PPCContext& ctx, uint8_t* base, Net& n)
    {
        if (!mp::hybrid::Enabled())
            return;
        // Sent per player below (Peer(slot) of each link), never on State(): that is the client's link to the host.
        std::vector<mp::proto::PlayerState> states;
        states.reserve(n.players);
        for (uint32_t slot = 0; slot < n.players && slot < mp::MAX_PLAYERS; ++slot)
        {
            // slot g's actor is player index g on the host (host is slot 0).
            uint32_t actor = PlayerActor(slot);
            uint32_t xf = actor ? LoadBE32(actor + 44) : 0;
            if (!GuestPointer(xf))
                continue;
            mp::proto::PlayerState st{};
            st.slot = uint8_t(slot);
            st.flags = mp::PlayerOnFoot(slot) ? 1 : 0;
            st.anim = 0;
            uint64_t name = actor ? NameOf(actor) : 0;
            st.actorNameHi = uint32_t(name >> 32);
            st.actorNameLo = uint32_t(name);
            st.pos[0] = LoadF(xf + 48);
            st.pos[1] = LoadF(xf + 52);
            st.pos[2] = LoadF(xf + 56);
            // Rotation rows as a simple basis; we send row0/row1/row2 packed as quat-ish placeholder.
            // For now store forward/right/up in rot slots as a best-effort orientation carrier.
            // (Proper quat extraction can be added later; interpolation uses nlerp on these.)
            st.rot[0] = LoadF(xf + 0);
            st.rot[1] = LoadF(xf + 4);
            st.rot[2] = LoadF(xf + 8);
            float len = std::sqrt(st.rot[0]*st.rot[0]+st.rot[1]*st.rot[1]+st.rot[2]*st.rot[2]+0.0001f);
            st.rot[3] = len; // length marker (receiver normalizes)
            // Velocity: approximate from last sent position.
            static float lastPos[mp::MAX_PLAYERS][3]{};
            static bool haveLast[mp::MAX_PLAYERS]{};
            if (haveLast[slot])
            {
                st.vel[0] = (st.pos[0] - lastPos[slot][0]) * float(n.hz);
                st.vel[1] = (st.pos[1] - lastPos[slot][1]) * float(n.hz);
                st.vel[2] = (st.pos[2] - lastPos[slot][2]) * float(n.hz);
            }
            lastPos[slot][0] = st.pos[0]; lastPos[slot][1] = st.pos[1]; lastPos[slot][2] = st.pos[2];
            haveLast[slot] = true;
            states.push_back(st);
        }
        if (states.empty())
            return;

        std::vector<uint8_t> payload = mp::hybrid::EncodePlayerSnapshot(uint32_t(n.frames), states.data(), states.size());
        if (payload.empty())
            return;

        auto sendPerPeer = [&](mp::proto::Channel ch, mp::proto::Msg msg, const std::vector<uint8_t>& pl) {
            for (uint32_t peer = 1; peer < n.players; ++peer)
            {
                mp::hybrid::PeerState& peerState = mp::hybrid::Peer(peer);
                peerState.active = true;
                std::vector<uint8_t> wire = mp::hybrid::BuildPacket(peerState, ch, msg,
                                                                    uint8_t(n.slot), uint32_t(n.frames), pl, mp::NowMs());
                if (!wire.empty())
                    SendToSlot(n, peer, wire.data(), wire.size());
                if (msg == mp::proto::Msg::Snapshot) peerState.metrics.snapshotsSent++;
            }
        };

        sendPerPeer(mp::proto::Channel::Unreliable, mp::proto::Msg::Snapshot, payload);

        // Riders-style periodic sync check (desync signal). Cheap hash over key player state.
        if (uint64_t syncNow = mp::NowMs(); syncNow - n.lastSyncCheck >= 1000)
        {
            n.lastSyncCheck = syncNow;  // once a second, as the 60 Hz frame count gave at 60 FPS
            uint32_t hash = mp::hybrid::HashPlayers(states.data(), states.size());
            std::vector<uint8_t> sp = mp::hybrid::EncodeSyncCheck(uint32_t(n.frames), hash);
            sendPerPeer(mp::proto::Channel::Unreliable, mp::proto::Msg::SyncCheck, sp);
        }

        mp::hybrid::MaybeLogMetrics(mp::hybrid::Peer(0), mp::NowMs());
    }

    // CRASH_MP_DIGEST_MS: how often the host sends its world digest (default 1000; 0 = off). Hybrid only.
    uint64_t DigestMs()
    {
        static const uint64_t ms = [] {
            const char* e = getenv("CRASH_MP_DIGEST_MS");
            return e && *e ? uint64_t(strtoull(e, nullptr, 10)) : uint64_t(1000);
        }();
        return ms;
    }

    // An actor as the digest sees it: name, hitpoints, class (its controller's vtable) and where it is.
    bool DigestOf(PPCContext& ctx, uint8_t* base, uint32_t actor, mp::hybrid::DigestEntry& e)
    {
        Record r;
        if (!Read(ctx, base, actor, r))
            return false;
        e.name = r.name;
        e.hitpoints = r.hitpoints;
        uint32_t controller = LoadBE32(actor + 0x1C);
        e.kind = GuestPointer(controller) ? LoadBE32(controller) : 0;
        e.pos[0] = r.m[9];
        e.pos[1] = r.m[10];
        e.pos[2] = r.m[11];
        return true;
    }

    // Host: every actor's name, hitpoints, class and place, to every client (Unreliable; the client compares,
    // CompareDigest).
    static void HybridSendWorldDigest(PPCContext& ctx, uint8_t* base, Net& n, uint64_t now)
    {
        if (!mp::hybrid::Enabled() || !DigestMs() || now - n.lastDigest < DigestMs())
            return;
        n.lastDigest = now;
        std::vector<mp::hybrid::DigestEntry> entries;
        for (uint32_t actor : Actors())
        {
            mp::hybrid::DigestEntry e;
            if (DigestOf(ctx, base, actor, e))
                entries.push_back(e);
        }
        std::vector<std::vector<uint8_t>> chunks = mp::hybrid::EncodeWorldDigest(uint32_t(n.frames), entries.data(), entries.size());
        for (uint32_t peer = 1; peer < n.players; ++peer)
        {
            mp::hybrid::PeerState& ps = mp::hybrid::Peer(peer);
            ps.active = true;
            for (const auto& pl : chunks)
            {
                std::vector<uint8_t> wire = mp::hybrid::BuildPacket(ps, mp::proto::Channel::Unreliable,
                                                                    mp::proto::Msg::WorldDigest, uint8_t(n.slot),
                                                                    uint32_t(n.frames), pl, mp::NowMs());
                if (!wire.empty())
                    SendToSlot(n, peer, wire.data(), wire.size());
            }
        }
    }

    // The host hides a remote player until its machine plays in this level, then keeps it for the rest of the
    // level. Lobby sessions only (the CRASH_MP_ROLE tests gate nobody).
    void GatePlayers(PPCContext& ctx, uint8_t* base, Net& n)
    {
        if (mp::lobby::GetState() != mp::lobby::State::Hosting)
            return;
        std::vector<mp::lobby::Player> roster = mp::lobby::Players();
        for (uint32_t i = 1; i < n.players && i < mp::MAX_PLAYERS; ++i)
        {
            uint32_t slot = SlotOf(n.slot, i);
            if (slot >= mp::MAX_PLAYERS ||
                std::none_of(roster.begin(), roster.end(), [slot](const mp::lobby::Player& p) { return p.slot == slot && !p.me; }))
                continue;
            if (n.remoteInPlay[slot] && mp::NowMs() - n.remotePosAt[slot] < 1000)
                n.playedHere[slot] = true;
            mp::SetPlayerPresent(ctx, base, i, n.playedHere[slot]);
        }
    }

    // Client: too far from the host's player for too long, it is brought back beside it (mp_tether.h).
    void KeepTogether(PPCContext& ctx, uint8_t* base, Net& n)
    {
        uint32_t me = PlayerActor(0), host = PlayerActor(LocalIndex(n.slot, 0));
        auto at = [](uint32_t actor, float out[3]) {
            uint32_t xf = actor ? LoadBE32(actor + 44) : 0;
            if (!GuestPointer(xf))
                return false;
            out[0] = LoadF(xf + 48), out[1] = LoadF(xf + 52), out[2] = LoadF(xf + 56);
            return true;
        };
        float there[3], mine[3], target[3];
        if (at(host, there) && at(me, mine) && mp::tether::Tick(0, there, mine))
        {
            mp::tether::Target(there, target);
            TeleportPlayer(ctx, base, me, target[0], target[1], target[2]);
        }
    }

    void HostTick(PPCContext& ctx, uint8_t* base, Net& n)
    {
        HostReceive(n);
        ApplyHits(ctx, base, n);
        ApplyPickups(ctx, base, n);
        HostTestTeleport(ctx, base);
        uint64_t now = mp::NowMs();
        n.frames++;
        if (now - n.lastSend < uint64_t(1000 / n.hz))
            return;
        n.lastSend = now;
        bool full = now - n.lastFull >= 1000;
        if (full)
        {
            n.lastFull = now;
            std::erase_if(n.brokenUntil, [&](const auto& b) { return now >= b.second + 1000; });
        }

        std::vector<uint32_t> actors = Actors();
        n.lastActorCount = actors.size();
        std::vector<uint8_t> packet;
        uint32_t count = 0;
        auto begin = [&] {
            packet.clear();
            Put32(packet, MAGIC);
            Put32(packet, 0);  // the sequence (Flush)
            Put32(packet, 0);
            Put32(packet, uint32_t(now));
            count = 0;
        };
        begin();
        for (uint32_t actor : actors)
        {
            Record r;
            if (!Read(ctx, base, actor, r))
                continue;
            // What a client uses: the players' hitpoints, the characters' transforms (IsCharacter) and the
            // hitpoints of whatever can be hit (a breakable's 0).
            if (!(r.flags & 1) && r.hitpoints < 0 && !IsCharacter(actor))
                continue;
            auto it = n.sent.find(r.name);
            // A little longer than it changes: the clients draw it between two records.
            uint64_t& changed = n.changedAt[r.name];
            if (it == n.sent.end() || Changed(it->second, r))
                changed = now;
            else if (!full && now - changed > 250)
                continue;
            n.sent[r.name] = r;
            Put32(packet, uint32_t(r.name >> 32));
            Put32(packet, uint32_t(r.name));
            for (float f : r.m)
            {
                uint32_t bits;
                memcpy(&bits, &f, 4);
                Put32(packet, bits);
            }
            uint32_t bits;
            memcpy(&bits, &r.hitpoints, 4);
            Put32(packet, bits);
            Put32(packet, r.flags);
            memcpy(&bits, &r.stun, 4);
            Put32(packet, bits);
            for (uint32_t v : { r.node.sequence, r.node.node, r.node.exit, r.node.tree1, r.node.tree2 })
                Put32(packet, v);
            n.records++;
            if (++count == (MAX_PACKET - HEADER) / RECORD)
            {
                Flush(n, packet, count);
                begin();
            }
        }
        Flush(n, packet, count);
        n.snapshots++;
        HybridSendPlayerSnapshot(ctx, base, n);
        HybridSendWorldDigest(ctx, base, n, now);
        if (mp::Trace() && now - n.lastSyncTrace >= 250)
        {
            n.lastSyncTrace = now;
            TracePlayers("host", now);
            if (n.frames % 2)
                TraceEnemies("host", now);
        }

        if (now - n.lastStats >= 5000)
        {
            double seconds = n.lastStats ? (now - n.lastStats) / 1000.0 : 5.0;
            Log("[mp] host: %zu actors in the stream manager, %.1f snapshots/s, %.1f records/s, %.1f packets/s, "
                "%.1f KB/s (%.1f kbit/s) raw; compact estimate %.1f KB/s; client pad %.1f packets/s, buttons %04X",
                n.lastActorCount, n.snapshots / seconds, n.records / seconds, n.packets / seconds, n.bytes / seconds / 1024,
                n.bytes * 8 / seconds / 1000, (n.records * 24.0 + n.packets * 36.0) / seconds / 1024,
                n.padPackets / seconds, n.remotePad[1].wButtons);
            n.padPackets = 0;
            n.lastStats = now;
            n.snapshots = n.records = n.packets = n.bytes = 0;
        }
    }

    // Client: one chunk of the host's world digest. A digest is complete when all its chunks came; a chunk of an
    // older tick is dropped, a newer tick starts over (a lost chunk loses only its digest).
    void ReceiveDigestChunk(Net& n, const uint8_t* payload, size_t size)
    {
        uint32_t tick = 0;
        uint8_t index = 0, chunks = 0;
        std::vector<mp::hybrid::DigestEntry> part;
        if (!mp::hybrid::DecodeWorldDigestChunk(payload, size, tick, index, chunks, part))
            return;
        if (n.digest.chunks && tick < n.digest.tick)
            return;  // an older digest
        if (n.digest.ready && tick == n.digest.tick)
            return;  // this one is complete already
        if (tick != n.digest.tick || n.digest.chunks != chunks || n.digest.got.size() != chunks)
        {
            n.digest.tick = tick;
            n.digest.chunks = chunks;
            n.digest.parts.assign(chunks, {});
            n.digest.got.assign(chunks, false);
            n.digest.ready = false;
        }
        if (n.digest.got[index])
            return;
        n.digest.parts[index] = std::move(part);
        n.digest.got[index] = true;
        if (std::find(n.digest.got.begin(), n.digest.got.end(), false) != n.digest.got.end())
            return;
        n.digest.entries.clear();
        for (const auto& p : n.digest.parts)
            n.digest.entries.insert(n.digest.entries.end(), p.begin(), p.end());
        n.digest.ready = true;
        n.digestAt = mp::NowMs();
        if (n.digestStalled)
        {
            n.digestStalled = false;
            Log("[mp][world] world digests from the host are back (tick %u)", tick);
        }
    }

    // Client: the same enemy under another number (each machine's spawners count their own). The host's name is
    // given to the unmatched local character of its class nearest to it, which is then mirrored, hit and removed
    // as that one; without this it stood where this machine's AI left it, and the host's enemy was not seen.
    constexpr float PAIR_REACH = 30.0f, ACCESSORY_REACH = 2.5f;

    void PairCharacters(PPCContext& ctx, uint8_t* base, Net& n)
    {
        std::unordered_map<uint64_t, const mp::hybrid::DigestEntry*> host;
        for (const auto& e : n.digest.entries)
            host[e.name] = &e;
        std::vector<uint32_t> actors = Actors();
        std::unordered_set<uint64_t> raw, claimed;
        for (uint32_t actor : actors)
            raw.insert(RawName(actor));
        std::erase_if(g_alias, [&](const auto& a) {
            return !raw.count(a.first) || !host.count(a.second) || raw.count(a.second);
        });
        struct Free
        {
            uint64_t raw;
            mp::hybrid::DigestEntry e;
        };
        std::vector<Free> unmatched;
        for (uint32_t actor : actors)
        {
            uint64_t name = NameOf(actor);
            claimed.insert(name);
            mp::hybrid::DigestEntry e;
            if (!host.count(name) && (IsCharacter(actor) || IsAccessory(actor)) && DigestOf(ctx, base, actor, e))
                unmatched.push_back({ RawName(actor), e });
        }
        for (const auto& [name, h] : host)
        {
            if (claimed.count(name))
                continue;
            size_t best = unmatched.size();
            // An accessory is where its wearer is: it pairs once the wearer has been paired and taken to the host's
            // place. With the characters' reach it paired with another wearer's (that one left bare).
            float limit = h->kind == ACCESSORY_VTABLE ? ACCESSORY_REACH : PAIR_REACH, reach = limit * limit;
            for (size_t i = 0; i < unmatched.size(); ++i)
            {
                if (unmatched[i].e.kind != h->kind)
                    continue;
                float dx = unmatched[i].e.pos[0] - h->pos[0], dy = unmatched[i].e.pos[1] - h->pos[1],
                      dz = unmatched[i].e.pos[2] - h->pos[2];
                if (float d = dx * dx + dy * dy + dz * dz; d < reach)
                    reach = d, best = i;
            }
            if (best == unmatched.size())
                continue;
            g_alias[unmatched[best].raw] = name;
            n.absentFor.erase(unmatched[best].raw);
            if (mp::Trace())
                Log("[mp][pair] local %016llX is the host's %016llX", (unsigned long long)unmatched[best].raw,
                    (unsigned long long)name);
            unmatched.erase(unmatched.begin() + best);
        }
    }

    // Client: the collectables that fly out of dead enemies come from a pool, and each machine picks other members and
    // scatters them: the host's names are not here and ours are not there. A local collectable the host does not have
    // is given the name of a host collectable this machine does not have, nearest first (greedy over all the pairs
    // within PAIR_COLLECTABLE_REACH), as PairCharacters does for characters: its pickups and removals then use the
    // host's name. A level's own items have the same name on both machines and need no pairing.
    constexpr float PAIR_COLLECTABLE_REACH = 60.0f, COLLECTABLE_MOVE = 0.75f;
    constexpr uint32_t COLLECTABLE_MOVED_AFTER = 2, COLLECTABLE_ABSENT_AFTER = 3;

    uint32_t ControllerKind(uint32_t actor)
    {
        uint32_t controller = LoadBE32(actor + 0x1C);
        return GuestPointer(controller) ? LoadBE32(controller) : 0;
    }

    void PairCollectables(PPCContext& ctx, uint8_t* base, Net& n)
    {
        std::unordered_set<uint64_t> hostNames, here;  // the host's names; every name on this machine (aliases included)
        for (const auto& e : n.digest.entries)
            hostNames.insert(e.name);
        struct Free
        {
            uint64_t raw;
            mp::hybrid::DigestEntry e;
        };
        std::vector<Free> locals;
        for (uint32_t actor : Actors())
        {
            uint64_t name = NameOf(actor);
            here.insert(name);
            mp::hybrid::DigestEntry e;
            if (ControllerKind(actor) == COLLECTABLE_VTABLE && !hostNames.count(name) && DigestOf(ctx, base, actor, e))
                locals.push_back({ RawName(actor), e });
        }
        std::vector<const mp::hybrid::DigestEntry*> freeHost;  // the host's collectables no local actor has
        for (const auto& e : n.digest.entries)
            if (e.kind == COLLECTABLE_VTABLE && !here.count(e.name) && !mp::drops::Knows(e.name))
                freeHost.push_back(&e);
        if (locals.empty() || freeHost.empty())
            return;
        struct Cand
        {
            float d;
            size_t i, j;
        };
        std::vector<Cand> cands;
        const float reach = PAIR_COLLECTABLE_REACH * PAIR_COLLECTABLE_REACH;
        for (size_t i = 0; i < locals.size(); ++i)
            for (size_t j = 0; j < freeHost.size(); ++j)
            {
                float dx = locals[i].e.pos[0] - freeHost[j]->pos[0], dy = locals[i].e.pos[1] - freeHost[j]->pos[1],
                      dz = locals[i].e.pos[2] - freeHost[j]->pos[2];
                if (float d = dx * dx + dy * dy + dz * dz; d < reach)
                    cands.push_back({ d, i, j });
            }
        std::stable_sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.d < b.d; });
        std::vector<bool> usedLocal(locals.size()), usedHost(freeHost.size());
        for (const Cand& c : cands)
        {
            if (usedLocal[c.i] || usedHost[c.j])
                continue;
            usedLocal[c.i] = usedHost[c.j] = true;
            g_alias[locals[c.i].raw] = freeHost[c.j]->name;
            n.absentFor.erase(locals[c.i].raw);
            if (mp::Trace())
                Log("[mp][pair] local collectable %016llX is the host's %016llX", (unsigned long long)locals[c.i].raw,
                    (unsigned long long)freeHost[c.j]->name);
        }
    }

    // Client: a collectable (paired, or of the same name) is off the host's place by more than COLLECTABLE_MOVE for
    // COLLECTABLE_MOVED_AFTER digests in a row: it is taken to the host's place (through its physics, as ApplyPickups
    // does for the pickups).
    void MoveCollectables(PPCContext& ctx, uint8_t* base, Net& n, const std::unordered_map<uint64_t, mp::hybrid::DigestEntry>& host,
                          const std::unordered_map<uint64_t, mp::hybrid::DigestEntry>& local)
    {
        for (const auto& [name, h] : host)
        {
            auto it = local.find(name);
            if (h.kind != COLLECTABLE_VTABLE || it == local.end() || mp::drops::Knows(name))
            {
                n.movedFor.erase(name);  // a host's drop is put at rest by its state words (mp_drops.cpp)
                continue;
            }
            float dx = h.pos[0] - it->second.pos[0], dy = h.pos[1] - it->second.pos[1], dz = h.pos[2] - it->second.pos[2];
            if (dx * dx + dy * dy + dz * dz <= COLLECTABLE_MOVE * COLLECTABLE_MOVE)
            {
                n.movedFor.erase(name);
                continue;
            }
            if (++n.movedFor[name] < COLLECTABLE_MOVED_AFTER)
                continue;
            n.movedFor.erase(name);
            for (uint32_t actor : Actors())
                if (NameOf(actor) == name)
                {
                    if (uint32_t physics = FindPhysics(n, actor))
                        TeleportPhysics(ctx, base, physics, h.pos[0], h.pos[1], h.pos[2]);
                    else if (uint32_t xf = LoadBE32(actor + 44); GuestPointer(xf))
                        for (int c = 0; c < 3; ++c)
                            StoreF(xf + 48 + c * 4, h.pos[c]);
                    if (mp::Trace())
                        Log("[mp][pair] collectable %016llX moved to the host's place", (unsigned long long)name);
                    break;
                }
        }
    }

    // Client: the host's digest against this machine's actors. A name only one side has, or whose hitpoints
    // differ (players excluded: each machine keeps its own), is a mismatch; one seen on two digests in a row is
    // persistent and gets logged with its numbers. Run on the game thread, in the level.
    void CompareDigest(PPCContext& ctx, uint8_t* base, Net& n)
    {
        if (!n.digest.ready)
            return;
        n.digest.ready = false;
        if (Elsewhere(n, n.hostLevel))
        {
            // The host's world is another level's: what it lacks of this one is not gone (removing it crashed).
            n.absentFor.clear();
            n.pendingRemove.clear();
            n.hostHad.clear();
            n.movedFor.clear();
            return;
        }
        // The first digest of a level only counts: nothing is removed on it (it may be the last level's).
        bool settled = ++n.levelDigests > 1;
        PairCharacters(ctx, base, n);
        PairCollectables(ctx, base, n);
        std::unordered_map<uint64_t, mp::hybrid::DigestEntry> host;
        for (const auto& e : n.digest.entries)
            host[e.name] = e;
        std::unordered_map<uint64_t, mp::hybrid::DigestEntry> local;
        for (uint32_t actor : Actors())
        {
            mp::hybrid::DigestEntry e;
            if (DigestOf(ctx, base, actor, e))
                local[e.name] = e;
        }
        std::unordered_set<uint64_t> players;
        for (uint32_t i = 0; i < n.players && i < mp::MAX_PLAYERS; ++i)
            if (uint32_t actor = PlayerActor(i))
                players.insert(NameOf(actor));

        // H: only the host has it, L: only this machine, P: both, hitpoints differ (players excluded: each
        // machine keeps its own hitpoints).
        struct Example
        {
            char kind;
            uint64_t name;
        };
        std::unordered_set<uint64_t> now;
        std::vector<Example> examples;
        size_t onlyHost = 0, onlyLocal = 0, hpDiff = 0;
        for (const auto& [name, h] : host)
        {
            auto it = local.find(name);
            if (it == local.end())
            {
                onlyHost++;
                now.insert(name);
                examples.push_back({ 'H', name });
            }
            else if (!players.count(name) && h.hitpoints >= 0 && it->second.hitpoints >= 0 &&
                     std::fabs(h.hitpoints - it->second.hitpoints) > 0.5f)
            {
                hpDiff++;
                now.insert(name);
                examples.push_back({ 'P', name });
            }
        }
        std::vector<uint64_t> lacking;
        for (const Example& e : examples)
            if (e.kind == 'H')
                lacking.push_back(e.name);
        mp::drops::Missing(lacking);
        for (const auto& [name, l] : local)
            if (!host.count(name))
            {
                onlyLocal++;
                now.insert(name);
                examples.push_back({ 'L', name });
            }
        // A Fodder this machine has and the host does not, in two digests in a row: removed here (ApplyRemovals). A
        // breakable only the host's hits had (in hostHad) likewise. A collectable the host does not have (and could
        // not be paired) goes after COLLECTABLE_ABSENT_AFTER digests in a row, also when this machine only ever had it:
        // a pool drop this machine picked the wrong way would otherwise stay as a duplicate. A name that is back on the
        // host starts over.
        for (const auto& [name, h] : host)
            if (h.kind == COLLECTABLE_VTABLE || h.kind == BREAKABLE_VTABLE)
                n.hostHad.insert(name);
        for (const auto& [name, l] : local)
        {
            bool collectable = l.kind == COLLECTABLE_VTABLE;
            bool removable = !host.count(name) && (l.kind == FODDER_VTABLE || collectable ||
                                                   (l.kind == BREAKABLE_VTABLE && n.hostHad.count(name)));
            if (!removable)
            {
                n.absentFor.erase(name);
                continue;
            }
            uint32_t absent = ++n.absentFor[name];
            if (collectable)
            {
                if (absent >= COLLECTABLE_ABSENT_AFTER && settled)
                    n.pendingRemove.push_back(name);
                continue;
            }
            // Two digests in a row: an enemy dies as the game kills it (drops and counts included); what is
            // still here REMOVE_AFTER digests later (or cannot be hit) is deleted.
            if (absent == 2 || absent >= REMOVE_AFTER)
                n.pendingRemove.push_back(name);
        }
        MoveCollectables(ctx, base, n, host, local);
        std::unordered_set<uint64_t> previous = std::move(n.lastMismatch);
        n.lastMismatch = now;
        size_t persistent = 0;
        for (uint64_t name : now)
            if (previous.count(name))
                persistent++;
        n.digests++;
        n.digestsPersistent += persistent ? 1 : 0;
        if (!persistent && n.digests % 10 != 1)
            return;
        // Only the persistent ones are named (a transient is not a divergence): class, place, hitpoints.
        std::string line;
        int shown = 0;
        for (const Example& ex : examples)
        {
            if (!previous.count(ex.name) || shown++ >= 8)
                continue;
            const mp::hybrid::DigestEntry* e = ex.kind == 'L' ? &local[ex.name] : &host[ex.name];
            char item[160];
            if (ex.kind == 'P')
                snprintf(item, sizeof(item), " P%016llX %08X (%.0f,%.0f,%.0f) hp %.1f/%.1f",
                         (unsigned long long)ex.name, e->kind, e->pos[0], e->pos[1], e->pos[2],
                         host[ex.name].hitpoints, local[ex.name].hitpoints);
            else
                snprintf(item, sizeof(item), " %c%016llX %08X (%.0f,%.0f,%.0f) hp %.1f", ex.kind,
                         (unsigned long long)ex.name, e->kind, e->pos[0], e->pos[1], e->pos[2], e->hitpoints);
            line += item;
        }
        Log("[mp][world] digest tick=%u host=%zu local=%zu onlyHost=%zu onlyLocal=%zu hpDiff=%zu persistent=%zu:%s",
            n.digest.tick, host.size(), local.size(), onlyHost, onlyLocal, hpDiff, persistent, line.c_str());
    }

    void ClientReceive(Net& n)
    {
        uint8_t buffer[2048];
        for (;;)
        {
            sockaddr_in from{};
            int got = 0;
            if (!PopPacket(n, buffer, sizeof(buffer), got, from))
                break;
            if (n.useRelay ? !SameAddress(from, n.relay) : !SameAddress(from, n.peer))
                continue;  // only the host's (it passes the other clients' pads on)
            if (mp::hybrid::Enabled() && got >= int(mp::channel::HEADER_SIZE) && Get32(buffer) == mp::channel::PROTOCOL)
            {
                mp::hybrid::PeerState& ps = mp::hybrid::State();
                ps.active = true;
                mp::channel::Header h;
                const uint8_t* payload = nullptr;
                size_t payloadSize = 0;
                if (mp::hybrid::AcceptPacket(ps, buffer, size_t(got), h, payload, payloadSize))
                {
                    if (h.msg == mp::proto::Msg::Snapshot)
                    {
                        uint32_t tick = 0;
                        std::vector<mp::proto::PlayerState> players;
                        if (mp::hybrid::DecodePlayerSnapshot(payload, payloadSize, tick, players))
                        {
                            mp::hybrid::IngestSnapshot(ps, tick, mp::NowMs(), players);
                            // Local hash from received authoritative snapshot (v1 diagnostic; phase 4 compares full state).
                            (void)mp::hybrid::HashPlayers(players.data(), players.size());
                        }
                    }
                    else if (h.msg == mp::proto::Msg::Input)
                    {
                        uint8_t inSlot = 0; uint32_t inTick = 0;
                        std::vector<mp::proto::InputSample> inputs;
                        if (mp::hybrid::DecodeInputBundle(payload, payloadSize, inSlot, inTick, inputs))
                        {
                            ps.lastInputTick = inTick;
                            ps.metrics.inputsRecv++;
                        }
                    }
                    else if (h.msg == mp::proto::Msg::SyncCheck)
                    {
                        uint32_t tick = 0, hash = 0;
                        if (mp::hybrid::DecodeSyncCheck(payload, payloadSize, tick, hash))
                        {
                            // Compare against last hash we computed from a host snapshot at same tick.
                            // (Simple v1: log mismatch; full resync request comes in phase 4.)
                            static uint32_t s_lastHostHash = 0;
                            static uint32_t s_lastHostHashTick = 0;
                            s_lastHostHash = hash;
                            s_lastHostHashTick = tick;
                            // We can't compare directly to local-sim hash here because client is proxying
                            // remote players; log receipt for diagnostics.
                            if (mp::Trace())
                                Log("[mp][hybrid] sync tick=%u hash=%08X", tick, hash);
                        }
                    }
                    else if (h.msg == mp::proto::Msg::WorldDigest)
                        ReceiveDigestChunk(n, payload, payloadSize);
                }
                // Don't continue; also let legacy path ignore it (it won't match CMP2/CMI2 etc.)
                continue;
            }
            if (ReceiveEvents(n, buffer, got, from) || ReceiveActions(n, buffer, got, from))
                continue;
            if (got >= int(STAGE_PACKET) && Get32(buffer) == STAGE_MAGIC)
            {
                uint32_t sequence = Get32(buffer + 4);
                if (Get32(buffer + 8) == n.slot ||
                    std::find(n.stagesDone.begin(), n.stagesDone.end(), sequence) != n.stagesDone.end())
                    continue;
                n.stagesDone.push_back(sequence);
                if (n.stagesDone.size() > 64)
                    n.stagesDone.pop_front();
                Net::Stage stage;
                stage.name = (uint64_t(Get32(buffer + 12)) << 32) | Get32(buffer + 16);
                uint32_t bits = Get32(buffer + 20);
                memcpy(&stage.strength, &bits, 4);
                bits = Get32(buffer + 24);
                memcpy(&stage.delta, &bits, 4);
                stage.titan = (uint64_t(Get32(buffer + 28)) << 32) | Get32(buffer + 32);
                if (!Elsewhere(n, n.hostLevel))
                    n.stages.push_back(stage);
                continue;
            }
            if (got < int(HEADER) || Get32(buffer) != MAGIC)
            {
                ReceivePad(n, buffer, got, from);
                continue;
            }
            uint32_t sequence = Get32(buffer + 4), count = Get32(buffer + 8);
            if (n.lastSequence && sequence > n.lastSequence + 1)
                n.lost += sequence - n.lastSequence - 1;
            if (sequence > n.lastSequence)
                n.lastSequence = sequence;
            n.lastPacketAt = mp::NowMs();
            n.hostLevel = count >> 16;
            n.hostLevelAt = n.lastPacketAt;
            count &= 0xFFFF;
            if (Elsewhere(n, n.hostLevel))
                continue;
            const uint8_t* p = buffer + HEADER;
            for (uint32_t i = 0; i < count && p + RECORD <= buffer + got; ++i, p += RECORD)
            {
                Record r;
                r.name = (uint64_t(Get32(p)) << 32) | Get32(p + 4);
                // Sent before the host's GONE for this name: the actor that is gone, not the new one with its name.
                if (auto gone = n.goneAt.find(r.name); gone != n.goneAt.end() && int32_t(Get32(buffer + 12) - gone->second.host) <= 0)
                    continue;
                for (int k = 0; k < 12; ++k)
                {
                    uint32_t bits = Get32(p + 8 + k * 4);
                    memcpy(&r.m[k], &bits, 4);
                }
                uint32_t bits = Get32(p + 56);
                memcpy(&r.hitpoints, &bits, 4);
                r.flags = Get32(p + 60);
                bits = Get32(p + 64);
                memcpy(&r.stun, &bits, 4);
                r.node = { Get32(p + 68), Get32(p + 72), Get32(p + 76), Get32(p + 80), Get32(p + 84) };
                r.at = mp::NowMs();
                if (Record& kept = n.latest[r.name]; !kept.at || sequence >= n.lastSequence)
                    kept = r;
                else
                    kept.at = r.at;  // a late packet
                if (mp::follow::Enabled() && !(r.flags & 1))
                {
                    mp::follow::Pose pose;
                    memcpy(pose.axes, r.m, sizeof(pose.axes));
                    memcpy(pose.pos, r.m + 9, sizeof(pose.pos));
                    pose.node = r.node;
                    mp::follow::Add(r.name, 0, Get32(buffer + 12), pose);
                }
                n.received++;
            }
        }
    }

    // After the client's own actor update: every mirrored actor gets the host's transform.
    // Client: the removals queued by CompareDigest, applied at the end of the actors' update (the game's own
    // delete request, as the host does for a pickup or a killed enemy). Looked up again from the live lists:
    // a pointer kept from an earlier frame may be freed. sub_820919F0 does nothing for an actor already queued.
    void ApplyRemovals(PPCContext& ctx, uint8_t* base, Net& n)
    {
        if (n.pendingRemove.empty())
            return;
        std::vector<uint64_t> names;
        names.swap(n.pendingRemove);
        n.removing = true;
        for (uint64_t name : names)
        {
            uint32_t found = 0;
            for (uint32_t actor : Actors())
                if (NameOf(actor) == name)
                {
                    found = actor;
                    break;
                }
            if (!found || LoadBE32(found) != CACTOR_VTABLE)
                continue;
            uint32_t controller = LoadBE32(found + 0x1C);
            uint32_t kind = GuestPointer(controller) ? LoadBE32(controller) : 0;
            if (kind != COLLECTABLE_VTABLE && kind != FODDER_VTABLE && kind != BREAKABLE_VTABLE)
                continue;
            auto absent = n.absentFor.find(name);
            if ((kind == FODDER_VTABLE || kind == BREAKABLE_VTABLE) && absent != n.absentFor.end() && absent->second < REMOVE_AFTER)
            {
                uint32_t damageable = FindDamageable(n, found);
                float hitpoints = damageable ? LoadF(LoadBE32(damageable + DAMAGEABLE_HITPOINTS)) : 0.0f;
                if (hitpoints <= 0 && damageable)
                    continue;  // dying already: its drops come at the end of that
                if (hitpoints > 0)
                {
                    n.applyingHitpoints = true;
                    LandHit(ctx, base, damageable, -double(hitpoints), 0);
                    n.applyingHitpoints = false;
                    if (mp::Trace())
                        Log("[mp][remove] %016llX killed (the host does not have it)", (unsigned long long)name);
                    continue;
                }
            }
            PPCContext call = ctx;
            call.r3.u64 = found;
            call.r4.u64 = 0;
            sub_820919F0(call, base);
            n.latest.erase(name);
            n.absentFor.erase(name);
            n.removals++;
            if (mp::Trace())
                Log("[mp][remove] %016llX class %08X removed (the host does not have it)", (unsigned long long)name, kind);
        }
        n.removing = false;
    }


    // Where the character is drawn this frame (and, CRASH_MP_CHARACTER_FOLLOW, put).
    const float* SmoothCharacter(Net& n, uint64_t name, const Record& r)
    {
        static const bool off = [] {
            const char* e = getenv("CRASH_MP_CHARACTER_SMOOTH");
            return e && !strcmp(e, "0");
        }();
        Shown& s = n.shown[name];
        uint64_t now = mp::NowMs();
        float dt = s.at ? float(std::min<uint64_t>(now - s.at, 100)) : 0.0f;
        if (r.at != s.recordAt)
        {
            // Two records bunched together still left the host a tick apart.
            float gap = std::max(float(r.at - s.recordAt), 1000.0f / float(n.hz)) / 1000.0f;
            float speed = 0;
            for (int i = 0; i < 3; ++i)
            {
                float now_ = s.recordAt && gap < 0.25f ? (r.m[9 + i] - s.record[i]) / gap : 0.0f;
                s.velocity[i] = s.recordAt && gap < 0.25f ? (s.velocity[i] + now_) / 2 : 0.0f;
                speed += s.velocity[i] * s.velocity[i];
                s.record[i] = r.m[9 + i];
            }
            if (speed > FASTEST * FASTEST)
                s.velocity[0] = s.velocity[1] = s.velocity[2] = 0;  // the host teleported it
            s.recordAt = r.at;
        }
        uint64_t age = now - r.at;
        float ahead = age < 100 ? float(std::min<uint64_t>(age, 66)) / 1000.0f : 0.0f;  // silent: it stopped
        float target[3], next[3], farSq = 0;
        for (int i = 0; i < 3; ++i)
        {
            target[i] = r.m[9 + i] + s.velocity[i] * ahead;
            farSq += (target[i] - s.pos[i]) * (target[i] - s.pos[i]);
        }
        bool jump = !s.at || farSq > SMOOTH_PAST * SMOOTH_PAST;
        float k = 1.0f - std::exp(-dt / SMOOTH_MS);
        for (int i = 0; i < 3; ++i)
        {
            if (off)
                next[i] = r.m[9 + i];
            else if (jump)
                next[i] = target[i];
            else
            {
                float carried = s.pos[i] + (ahead > 0 ? s.velocity[i] * dt / 1000.0f : 0.0f);
                next[i] = carried + (target[i] - carried) * k;
            }
            s.pos[i] = next[i];
        }
        s.at = now;
        return s.pos;
    }

    // Client: an enemy, or a titan nobody rides, as the host has it: its place (mp_follow.h) and its moves
    // (mp_actions.h). This machine's own while its player's hit is on its way to the host and back, while it dies,
    // and in a cutscene.
    void FollowHost(PPCContext& ctx, uint8_t* base, Net& n, uint32_t actor, uint64_t name, const Record& r)
    {
        // This name died here (ActorDeleted) less than 2 s ago and the host has not said it is gone: this actor is
        // the game's, not the host's (its samples are the dead one's).
        if (auto died = n.diedHere.find(name); died != n.diedHere.end() && mp::NowMs() - died->second < 2000)
        {
            mp::follow::Release(name);
            mp::actions::Free(actor);
            return;
        }
        if (mp::actions::RiderOf(actor) >= 0)
        {
            mp::follow::Release(name);
            mp::actions::Free(actor);
            return;  // its rider's machine moves it (FollowRiders)
        }
        uint32_t physics = FindPhysics(n, actor), damageable = FindDamageable(n, actor), xform = LoadBE32(actor + 44);
        auto predicted = n.predictedUntil.find(name);
        bool own = predicted != n.predictedUntil.end() && mp::NowMs() < predicted->second;
        bool dying = DiesAtZero(actor) &&
            (r.hitpoints == 0 || (damageable && LoadF(LoadBE32(damageable + DAMAGEABLE_HITPOINTS)) <= 0));
        if (!physics || own || dying || cutscenes::CutscenePlaying())
        {
            mp::follow::Release(name);
            mp::actions::Free(actor);
            return;
        }
        float here[3] = { LoadF(xform + 48), LoadF(xform + 52), LoadF(xform + 56) };
        float dx = here[0] - r.m[9], dy = here[1] - r.m[10], dz = here[2] - r.m[11];
        n.maxDrift = std::max(n.maxDrift, std::sqrt(dx * dx + dy * dy + dz * dz));
        mp::follow::Pose pose;
        if (!mp::follow::Get(name, 0, here, pose))
        {
            mp::actions::Free(actor);
            return;
        }
        mp::follow::SetTarget(actor, physics, pose);
        mp::actions::Drive(ctx, base, actor, pose.node);
        n.applied++;
    }

    // The titans the other players ride, where their machines have them.
    // The other players' copies on foot: where their machines have them. Their pads alone drift apart (an enemy's blow
    // lands on one machine and not on the other), and a copy that is not where its player is has enemies hit the air.
    bool FollowsPlayer(Net& n, uint32_t index)
    {
        static const bool off = [] {
            const char* e = getenv("CRASH_MP_FOLLOW_PLAYERS");
            return e && !strcmp(e, "0");
        }();
        uint32_t actor = PlayerActor(index);
        return !off && mp::follow::Enabled() && actor && mp::PlayerOnFoot(index) && !mp::HitpointsHeld(index) &&
               !mp::actions::TitanOf(index) && !mp::actions::InPair(actor) && !cutscenes::CutscenePlaying() &&
               mp::NowMs() >= n.quietUntil;
    }

    void FollowPlayers(Net& n)
    {
        for (uint32_t i = 1; i < n.players && i < mp::MAX_PLAYERS; ++i)
        {
            uint32_t slot = SlotOf(n.slot, i), actor = PlayerActor(i), xform = actor ? LoadBE32(actor + 44) : 0;
            bool inPlay, riding;
            {
                std::lock_guard<std::mutex> lock(n.padMutex);
                inPlay = n.remoteInPlay[slot] && mp::NowMs() - n.remotePosAt[slot] < 1000;
                riding = n.riding[slot];
            }
            uint32_t physics = actor ? FindPhysics(n, actor) : 0;
            float here[3]{};
            for (int k = 0; k < 3 && GuestPointer(xform); ++k)
                here[k] = LoadF(xform + 48 + k * 4);
            mp::follow::Pose pose;
            if (!inPlay || riding || !physics || !GuestPointer(xform) || !FollowsPlayer(n, i) ||
                !mp::follow::Get(mp::follow::WalkerKey(slot), slot, here, pose))
                mp::follow::Release(mp::follow::WalkerKey(slot));
            else
                mp::follow::SetTarget(actor, physics, pose);
        }
    }

    void FollowRiders(Net& n)
    {
        for (uint32_t i = 1; i < n.players && i < mp::MAX_PLAYERS; ++i)
        {
            uint32_t titan = mp::actions::TitanOf(i), slot = SlotOf(n.slot, i), xform = titan ? LoadBE32(titan + 44) : 0;
            bool riding;
            {
                std::lock_guard<std::mutex> lock(n.padMutex);
                riding = n.riding[slot];
            }
            uint32_t physics = titan ? FindPhysics(n, titan) : 0;
            if (!riding || !physics || !GuestPointer(xform) || cutscenes::CutscenePlaying())
            {
                mp::follow::Release(mp::follow::RiderKey(slot));
                continue;
            }
            float here[3] = { LoadF(xform + 48), LoadF(xform + 52), LoadF(xform + 56) };
            mp::follow::Pose pose;
            if (mp::follow::Get(mp::follow::RiderKey(slot), slot, here, pose))
                mp::follow::SetTarget(titan, physics, pose);
        }
    }

    void ClientApply(PPCContext& ctx, uint8_t* base, Net& n)
    {
        // Enemies this machine's game deleted (ActorDeleted): their samples are not the next actor's.
        for (uint64_t name : n.forgetNext)
            n.latest.erase(name);
        n.forgetNext.clear();
        if (n.latest.empty())
            return;
        // An actor the host removed (a dead enemy, a pickup taken) is no longer in its snapshots.
        if (uint64_t now = mp::NowMs(); now - n.lastPrune >= 500)
        {
            n.lastPrune = now;
            std::erase_if(n.latest, [now](const auto& e) { return now - e.second.at > RECORD_KEEP_MS; });
        }
        // The client plays its own slot as player 1: the host's record of player index g (slot g) goes on
        // this machine's player LocalIndex(slot, g); the players have the same names everywhere.
        uint32_t players[mp::MAX_PLAYERS];
        uint64_t playerNames[mp::MAX_PLAYERS];
        for (uint32_t i = 0; i < mp::MAX_PLAYERS; ++i)
        {
            players[i] = i < n.players ? PlayerActor(i) : 0;
            playerNames[i] = players[i] ? NameOf(players[i]) : 0;
        }
        static const bool follow = [] {
            const char* e = getenv("CRASH_MP_CHARACTER_FOLLOW");
            return e && !strcmp(e, "1");  // worse when measured: the picture moved more unevenly
        }();
        // The local actors from the live room lists, every frame: an actor the game removed (an enemy
        // killed, a pickup taken) must not get the host's transform written into its freed memory.
        n.local.clear();
        for (uint32_t actor : Actors())
            n.local[NameOf(actor)] = actor;
        // The host's stages (another player's hit took an actor to 0): landed here as that hit, once each; the
        // records' 0 for it (BROKEN_HOLD_MS) is then not applied again.
        for (const Net::Stage& stage : n.stages)
        {
            uint64_t name = stage.name;
            auto it = n.local.find(name);
            uint32_t damageable = it == n.local.end() ? 0 : FindDamageable(n, it->second);
            float hitpoints = damageable ? LoadF(LoadBE32(damageable + DAMAGEABLE_HITPOINTS)) : 0.0f;
            if (hitpoints <= 0 || LoadF(damageable + DAMAGEABLE_STRENGTH) > stage.strength + 0.01f)
                continue;  // down already, or a stage further on here
            n.brokenAt[name] = mp::NowMs();
            // The breakable takes its stage from the 0 a moment later: the records' 1 written first left it a
            // stage behind (its last stage never came, and a crash's hit broke it there).
            n.predictedUntil[name] = mp::NowMs() + PredictWindowMs();
            n.applyingHitpoints = true;
            // As a player's blow (a death with no damager drops nothing), or as the titan's that did it there.
            auto titan = stage.titan ? n.local.find(stage.titan) : n.local.end();
            LandHit(ctx, base, damageable, std::min(double(stage.delta), -double(hitpoints)),
                titan != n.local.end() ? titan->second : PlayerActor(LocalIndex(n.slot, 0)));
            n.applyingHitpoints = false;
            n.hitpointsApplied++;
            if (mp::Trace())
                Log("[mp] client: %08X's next stage (host)", uint32_t(name));
        }
        n.stages.clear();
        // Players run on their own inputs here (input mirroring) and their positions come from their own
        // machines (CorrectRemotePlayers): the host's records give them only their hitpoints.
        for (auto& [recordName, r] : n.latest)
        {
            uint64_t name = recordName;
            int player = -1;  // local index of the player this record drives
            for (uint32_t g = 0; g < n.players; ++g)
                if (playerNames[g] && name == playerNames[g])
                {
                    player = int(LocalIndex(n.slot, g));
                    name = playerNames[player];
                    break;
                }
            if (player < 0 && r.flags & 1)
                continue;  // a player this machine has not spawned (yet)
            auto it = n.local.find(name);
            if (it == n.local.end())
            {
                n.missing++;
                continue;
            }
            uint32_t xform = LoadBE32(it->second + 44);
            if (!xform)
                continue;
            if (player >= 0)
            {
                // A player not on foot (not shown yet) is the game's to move.
                if (!mp::PlayerOnFoot(uint32_t(player)))
                    continue;
                uint32_t index = uint32_t(player);
                // The players' hitpoints are the host's too (so a knock-out comes on every machine), except
                // while one is knocked out here or just back (the host's record may still say 0).
                n.recordHitpoints[index] = r.hitpoints;
                if (!mp::HitpointsHeld(index))
                    ApplyHitpoints(ctx, base, n, it->second, r, name, true);
                continue;
            }
            if (IsCharacter(it->second) && mp::follow::Enabled())
            {
                FollowHost(ctx, base, n, it->second, name, r);
                ApplyStun(ctx, base, n, it->second, r.stun);
            }
            else if (IsCharacter(it->second))
            {
                // How far this machine's own update had taken it from the host's place (stats).
                // The transform alone only moved the picture: the client's own physics kept the character where its
                // AI took it (up to 15 units away in a fight), and its hits, the players' hits on it and its
                // accessories were there. Past CHARACTER_SNAP it goes to the host's place through its physics.
                // Measured on the physics body: the transform holds what PlaceAgain drew, and measured on it the body
                // was never brought back (the players' hits and the enemies' are on the body).
                float body[3] = { LoadF(xform + 48), LoadF(xform + 52), LoadF(xform + 56) };
                if (auto s = n.shown.find(name); s != n.shown.end() && s->second.hasBody)
                {
                    memcpy(body, s->second.body, sizeof(body));
                    s->second.hasBody = false;
                }
                float dx = body[0] - r.m[9], dy = body[1] - r.m[10], dz = body[2] - r.m[11];
                float drift = std::sqrt(dx * dx + dy * dy + dz * dz);
                n.maxDrift = std::max(n.maxDrift, drift);
                // The titan this machine's player rides is driven here: moved only when far from the host's.
                if (LoadBE32(GAME_DATABASE + 24) == it->second && drift <= OWN_TITAN_PAST)
                {
                    ApplyStun(ctx, base, n, it->second, r.stun);
                    ApplyHitpoints(ctx, base, n, it->second, r, name);
                    continue;
                }
                const float* at = SmoothCharacter(n, name, r);
                // The physics goes there past CHARACTER_SNAP. CRASH_MP_CHARACTER_FOLLOW=1 (tests): every frame.
                float ex = body[0] - at[0], ey = body[1] - at[1], ez = body[2] - at[2];
                float off = std::sqrt(ex * ex + ey * ey + ez * ez);
                uint64_t& snapAt = n.characterSnapAt[name];
                bool snap = drift > n.characterSnap && mp::NowMs() - snapAt >= CHARACTER_SNAP_MS;
                if ((r.hitpoints != 0 || !DiesAtZero(it->second)) && (follow ? off > FOLLOW_PAST : snap))
                    if (uint32_t physics = FindPhysics(n, it->second))
                    {
                        TeleportPhysics(ctx, base, physics, at[0], at[1], at[2]);
                        if (snap)
                        {
                            snapAt = mp::NowMs();
                            n.characterSnaps++;
                            if (mp::Trace() && drift > 2.0f)
                                Log("[mp] client: %08X moved %.1f to the host's (%.1f, %.1f, %.1f), hp %.1f", uint32_t(name),
                                    drift, r.m[9], r.m[10], r.m[11], r.hitpoints);
                        }
                    }
                for (int row = 0; row < 3; ++row)
                    for (int c = 0; c < 3; ++c)
                        StoreF(xform + row * 16 + c * 4, r.m[row * 3 + c]);
                for (int c = 0; c < 3; ++c)
                    StoreF(xform + 48 + c * 4, at[c]);
                Shown& shown = n.shown[name];
                memcpy(shown.axes, r.m, sizeof(shown.axes));
                shown.placed = true;
                n.applied++;
                ApplyStun(ctx, base, n, it->second, r.stun);
            }
            ApplyHitpoints(ctx, base, n, it->second, r, name);
        }
        if (mp::Trace() && mp::NowMs() - n.lastSyncTrace >= 250)
        {
            n.lastSyncTrace = mp::NowMs();
            TracePlayers("client", n.lastSyncTrace);
            TraceEnemies("client", n.lastSyncTrace);
        }
        uint64_t now = mp::NowMs();
        if (now - n.lastStats >= 5000)
        {
            const Record* player = nullptr;
            for (auto& [name, r] : n.latest)
                if (r.flags & 1)
                    player = &r;
            Log("[mp] client: %zu actors mirrored (%llu writes, %llu without a local actor), %llu records received, "
                "%u packets lost; host player at (%.1f, %.1f, %.1f); %llu player teleports; hitpoints: %llu from the "
                "host, %llu local damages dropped; characters up to %.2f off before the write, %llu moved",
                n.latest.size(), (unsigned long long)n.applied, (unsigned long long)n.missing,
                (unsigned long long)n.received, n.lost, player ? player->m[9] : 0.f, player ? player->m[10] : 0.f,
                player ? player->m[11] : 0.f, (unsigned long long)n.teleports, (unsigned long long)n.hitpointsApplied,
                (unsigned long long)n.damageDropped, n.maxDrift, (unsigned long long)n.characterSnaps);
            uint64_t stepped, finished;
            mp::follow::Counts(stepped, finished);
            Log("[mp] follow: %llu moved by the game's step, %llu after it", (unsigned long long)stepped, (unsigned long long)finished);
            n.teleports = n.hitpointsApplied = n.damageDropped = 0;
            n.maxDrift = 0;
            n.characterSnaps = 0;
            n.lastStats = now;
            n.applied = n.missing = 0;
        }
    }
}

namespace mp
{
    void Reacted(uint32_t actor, const follow::Node& node);
    bool Online() { return Enabled() && N().role != Role::None; }

    uint32_t PlayerSlot(uint32_t index) { return Online() ? SlotOf(N().slot, index) : index; }

    float PlayerHitpoints(uint32_t index)
    {
        uint32_t damageable = FindDamageable(N(), PlayerActor(index));
        return damageable ? LoadF(LoadBE32(damageable + DAMAGEABLE_HITPOINTS)) : -1.0f;
    }

    void SetPlayerMaxHitpoints(uint32_t index, float value)
    {
        uint32_t damageable = FindDamageable(N(), PlayerActor(index));
        uint32_t max = damageable ? LoadBE32(damageable + 68) : 0, hp = damageable ? LoadBE32(damageable + DAMAGEABLE_HITPOINTS) : 0;
        if (!GuestPointer(max) || !GuestPointer(hp) || value <= 0)
            return;
        StoreF(max, value);
        if (LoadF(hp) > value)
            StoreF(hp, value);
    }

    float PlayerMaxHitpoints(uint32_t index)
    {
        uint32_t damageable = FindDamageable(N(), PlayerActor(index));
        uint32_t max = damageable ? LoadBE32(damageable + 68) : 0;
        return GuestPointer(max) ? LoadF(max) : -1.0f;
    }

    bool TeleportCrash(PPCContext& ctx, uint8_t* base, uint32_t crash, float x, float y, float z)
    {
        return TeleportPhysics(ctx, base, GuestPointer(crash) ? LoadBE32(crash + 0xDC) : 0, x, y, z);
    }

    void SendHit(Net& n, uint64_t name, float delta, float strength)
    {
        std::vector<uint8_t> packet;
        Put32(packet, HIT_MAGIC);
        Put32(packet, n.slot);
        Put32(packet, ++n.hitSequence);
        Put32(packet, uint32_t(name >> 32));
        Put32(packet, uint32_t(name));
        uint32_t bits;
        memcpy(&bits, &delta, 4);
        Put32(packet, bits);
        memcpy(&bits, &strength, 4);
        Put32(packet, bits);
        for (int copy = 0; copy < 2; ++copy)
            SendToPeers(n, packet.data(), packet.size());
    }

    void SendStage(Net& n, uint64_t name, uint32_t except, float strength, float delta, uint64_t titan)
    {
        std::vector<uint8_t> packet;
        Put32(packet, STAGE_MAGIC);
        Put32(packet, ++n.stageSequence);
        Put32(packet, except);
        Put32(packet, uint32_t(name >> 32));
        Put32(packet, uint32_t(name));
        uint32_t bits;
        memcpy(&bits, &strength, 4);
        Put32(packet, bits);
        memcpy(&bits, &delta, 4);
        Put32(packet, bits);
        Put32(packet, uint32_t(titan >> 32));
        Put32(packet, uint32_t(titan));
        for (int copy = 0; copy < 2; ++copy)
            SendToPeers(n, packet.data(), packet.size(), except);
    }

    bool IsPlayerActor(uint32_t actor)
    {
        for (uint32_t player : mp::PlayerActors())
            if (player == actor)
                return true;
        return false;
    }

    uint64_t SessionName(uint32_t actor) { return NameOf(actor); }

    // A client's own drain of a titan's stun meter, to the host.
    void SendStun(uint32_t actor, double delta)
    {
        uint64_t name = NameOf(actor);
        uint8_t data[12];
        float f = float(std::max(delta, -1.0e6));
        uint32_t bits;
        memcpy(&bits, &f, 4);
        ::Put32(data, uint32_t(name >> 32));
        ::Put32(data + 4, uint32_t(name));
        ::Put32(data + 8, bits);
        net::SendEvent(0, EVENT_STUN, data, sizeof(data));
    }

    double Stun(uint32_t jacking, double delta)
    {
        if (!Enabled() || !Online() || N().applyingStun)
            return delta;
        Net& n = N();
        uint32_t actor = LoadBE32(jacking + BEHAVIOUR_ACTOR);
        auto hit = n.lastHit.find(actor);
        int player = hit != n.lastHit.end() && NowMs() - hit->second.at < OWN_HIT_MS ? hit->second.player : -1;
        if (Trace())
            Log("[mp] stun meter of %08X: %.1f by player %d", uint32_t(NameOf(actor)), delta, player + 1);
        if (player > 0)
            return 0.0;  // its machine says
        if (player < 0 && delta < 0 && n.drains.size() < 64)
        {
            // The game drains the meter before it takes the hitpoints: whose hit this is, is not known yet. Another
            // player's drain is that machine's to say; applied here too the meters part and one falls stunned alone.
            n.drains.push_back({ jacking, actor, float(delta), -1 });
            return 0.0;
        }
        if (n.role == Role::Client && player == 0)
            SendStun(actor, delta);
        return delta;
    }

    // At the end of the frame: the drains held back, now that their hits have said whose they are.
    void SettleStuns(PPCContext& ctx, uint8_t* base, Net& n)
    {
        std::vector<Net::Drain> drains;
        drains.swap(n.drains);
        for (const Net::Drain& d : drains)
        {
            // Nobody's (no damage came with it) is the game's own: the host's to decide.
            if (d.player > 0 || (d.player < 0 && n.role == Role::Client) || !GuestPointer(d.jacking) ||
                LoadBE32(d.jacking) != JACKING_VTABLE || LoadBE32(d.jacking + BEHAVIOUR_ACTOR) != d.actor)
                continue;
            if (n.role == Role::Client)
                SendStun(d.actor, d.delta);
            PPCContext call = ctx;
            call.r3.u64 = d.jacking;
            call.f1.f64 = d.delta;
            n.applyingStun = true;
            sub_8211FD78(call, base);
            n.applyingStun = false;
        }
    }

    void Reacted(uint32_t actor, const follow::Node& node)
    {
        Net& n = N();
        if (n.role != Role::Client || !OwnHit(n, actor))
            return;
        uint64_t name = NameOf(actor);
        uint8_t data[20];
        ::Put32(data, uint32_t(name >> 32));
        ::Put32(data + 4, uint32_t(name));
        ::Put32(data + 8, (node.node << 16) | (node.exit & 0xFFFF));
        ::Put32(data + 12, node.tree1);
        ::Put32(data + 16, node.tree2);
        net::SendEvent(0, EVENT_REACT, data, sizeof(data));
    }

    double Hitpoints(uint32_t damageable, double delta, uint32_t damager)
    {
        if (!Enabled())
            return delta;
        Net& n = N();
        uint32_t actor = LoadBE32(damageable + BEHAVIOUR_ACTOR);
        if (!GuestPointer(actor))
            return delta;
        n.damageables[actor] = damageable;
        if (n.role == Role::None)
            return delta;
        mp::watch::Hit(actor, damager, float(delta), n.applyingHitpoints);
        if (Trace() && delta < 0)
            Log("[mp] %s: %08X takes %.1f (hitpoints %.1f)%s", n.role == Role::Host ? "host" : "client", uint32_t(NameOf(actor)),
                -delta, LoadF(LoadBE32(damageable + DAMAGEABLE_HITPOINTS)), n.applyingHitpoints ? " from the host" : "");
        if (delta < 0 && damager && !n.applyingHitpoints && !n.applyingHit)
            for (uint32_t i = 0; i < n.players && i < MAX_PLAYERS; ++i)
                if (PlayerActor(i) == damager || (actions::TitanOf(i) && actions::TitanOf(i) == damager))
                {
                    n.lastHit[actor] = { int(i), NowMs() };
                    for (Net::Drain& d : n.drains)
                        if (d.actor == actor && d.player < 0)
                            d.player = int(i);
                }
        // On the host a remote player's copy (where its pad and steering put it, a little off its machine's
        // place) hits nothing: its machine sends the hits its player made (HIT packets, ApplyHits). The copy
        // hit what the player missed there, or missed what it hit (the big mojo plant by the ice).
        if (n.role == Role::Host && delta < 0 && !n.applyingHit && damager && !IsPlayerActor(actor))
            for (uint32_t i = 1; i < n.players && i < MAX_PLAYERS; ++i)
                if (PlayerActor(i) == damager || (actions::TitanOf(i) && actions::TitanOf(i) == damager))
                {
                    n.copyHitsDropped++;
                    return 0.0;
                }
        if (n.role == Role::Host && delta < 0)
        {
            float hitpoints = LoadF(LoadBE32(damageable + DAMAGEABLE_HITPOINTS));
            if (hitpoints > 0 && hitpoints + float(delta) <= 0)
            {
                n.brokenUntil[NameOf(actor)] = NowMs() + BROKEN_HOLD_MS;
                if (!IsPlayerActor(actor))
                    SendStage(n, NameOf(actor), n.applyingHit ? n.hitSlot : ~0u, LoadF(damageable + DAMAGEABLE_STRENGTH),
                        float(delta), damager && !IsPlayerActor(damager) && IsCharacter(damager) ? NameOf(damager) : 0);
            }
        }
        if (n.role != Role::Client || delta >= 0 || n.applyingHitpoints)
            return delta;
        // A player the host mirrors, or an actor, takes its hits from the host's records only (a knocked-out
        // player, or one just back, keeps this machine's).
        for (uint32_t i = 0; i < MAX_PLAYERS; ++i)
            if (PlayerActor(i) == actor && HitpointsHeld(i))
                return delta;
        if (!n.latest.count(NameOf(actor)))
            return delta;
        // This machine's player's own hit: it lands here now (the break, the mojo) and goes to the host.
        if (damager && (damager == PlayerActor(0) || (actions::TitanOf(0) && damager == actions::TitanOf(0))) && !IsPlayerActor(actor))
        {
            actions::Free(actor);  // it flinches here at once
            uint64_t name = NameOf(actor), now = NowMs();
            n.predictedUntil[name] = now + PredictWindowMs();
            float hitpoints = LoadF(LoadBE32(damageable + DAMAGEABLE_HITPOINTS));
            if (hitpoints > 0 && hitpoints + float(delta) <= 0)
                n.brokenAt[name] = now;  // the host's 0 for it then is this break
            SendHit(n, name, float(delta), LoadF(damageable + DAMAGEABLE_STRENGTH));
            if (Trace())
                Log("[mp] client: hit %08X for %.1f sent to the host", uint32_t(name), -delta);
            return delta;
        }
        n.damageDropped++;
        return 0.0;
    }

    // How far the players may go apart (CRASH_MP_LEASH, units on the ground; 0 = no limit, the default: the
    // leash did not play well, 2026-10-29).
    float LeashUnits()
    {
        static float units = [] {
            const char* text = getenv("CRASH_MP_LEASH");
            return text && *text ? std::max(0.0f, float(atof(text))) : 0.0f;
        }();
        return units;
    }

    // The middle (x, z) of the players in play other than `index` (none knocked out).
    bool OthersCentre(const Net& n, uint32_t index, float& x, float& z)
    {
        x = z = 0;
        int count = 0;
        for (uint32_t i = 0; i < n.players && i < MAX_PLAYERS; ++i)
        {
            uint32_t actor = i == index || !mp::PlayerOnFoot(i) || mp::HitpointsHeld(i) ? 0 : PlayerActor(i);
            uint32_t xf = actor ? LoadBE32(actor + 44) : 0;
            if (!GuestPointer(xf))
                continue;
            x += LoadF(xf + 48), z += LoadF(xf + 56), ++count;
        }
        if (!count)
            return false;
        x /= count, z /= count;
        return true;
    }

    // A remote player's copy here more than STEER_FROM off (on the ground) from where its machine has it walks
    // there on its stick (Steer, RemotePad); past TELEPORT_PAST it is teleported (CorrectRemotePlayers).
    constexpr float STEER_FROM = 0.3f, TELEPORT_PAST = 4.0f;
    // After a cutscene: the game places players 1 and 2, then Gather (mp_players.cpp, +500 ms) the others.
    constexpr uint64_t CUTSCENE_QUIET_MS = 1500;

    // Each machine moves its own player and is the one that knows where it is: every other machine's copy
    // (played on the same pad, input mirroring) follows the position the owner sends with its pad, never
    // this machine's own player. Up to TELEPORT_PAST its stick walks it there (Steer): a teleport is a jump
    // and the falling animation, which the players saw every few seconds on the others. Teleported past
    // that (or `snap`, if larger), or standing still for 1.5 s still more than 0.6 off (a wall, another
    // player in the way). At most every 250 ms per player; a correction that does not hold (the place is
    // taken here, or the player slides off it) is tried 3 times, then left until the owner moves.
    // Not for a player knocked out or just back (it lies and comes back at the same place everywhere).
    void CorrectRemotePlayers(PPCContext& ctx, uint8_t* base, Net& n)
    {
        uint64_t now = mp::NowMs();
        // Real time since the last call (the smoothing is per second, so a 30 or 120 FPS machine moves the same).
        // Clamped to 0..0.1 s: a stall (a load, a menu) does not jump the copy.
        static uint64_t correctedAt = 0;
        float frameSeconds = correctedAt && now > correctedAt ? std::clamp(float(now - correctedAt) / 1000.0f, 0.0f, 0.1f) : 0.0f;
        correctedAt = now;
        if (cutscenes::CutscenePlaying() || now < n.quietUntil)
            return;
        for (uint32_t slot = 0; slot < n.players && slot < MAX_PLAYERS; ++slot)
        {
            uint32_t index = LocalIndex(n.slot, slot);
            float want[3];
            bool inPlay;
            uint64_t at;
            {
                std::lock_guard<std::mutex> lock(n.padMutex);
                memcpy(want, n.remotePos[slot], sizeof(want));
                inPlay = n.remoteInPlay[slot];
                at = n.remotePosAt[slot];
            }
            uint32_t actor = index ? PlayerActor(index) : 0;
            uint32_t xform = actor ? LoadBE32(actor + 44) : 0;
            // Hybrid mode: prefer interpolated snapshot target (plan: remote proxies interpolated/smoothed).
            if (mp::hybrid::Enabled())
            {
                mp::hybrid::PeerState& ps = mp::hybrid::State();
                mp::proto::PlayerState sampled{};
                if (mp::hybrid::SampleProxy(ps, slot, now, sampled))
                {
                    mp::interp::Buffer& buf = ps.interp.players[slot % mp::proto::MAX_PLAYERS];
                    // Seed smoother from current actor position if needed.
                    if (!buf.hasPose && GuestPointer(xform))
                    {
                        buf.pos[0] = LoadF(xform + 48);
                        buf.pos[1] = LoadF(xform + 52);
                        buf.pos[2] = LoadF(xform + 56);
                        buf.hasPose = true;
                    }
                    buf.SmoothToward(sampled, frameSeconds, false);
                    want[0] = buf.pos[0];
                    want[1] = buf.pos[1];
                    want[2] = buf.pos[2];
                    inPlay = (sampled.flags & 1) != 0;
                    at = now;
                }
            }
            if (!GuestPointer(xform) || !inPlay || !at || now - at > 1000 || !mp::PlayerOnFoot(index) || mp::HitpointsHeld(index))
                continue;
            float* last = n.lastRecordPos[index];
            if (std::abs(last[0] - want[0]) + std::abs(last[1] - want[1]) + std::abs(last[2] - want[2]) > 0.05f)
            {
                memcpy(last, want, sizeof(want));
                n.recordMovedAt[index] = now;
            }
            float here[3] = {LoadF(xform + 48), LoadF(xform + 52), LoadF(xform + 56)};
            float* mine = n.lastLocalPos[index];
            if (std::abs(mine[0] - here[0]) + std::abs(mine[1] - here[1]) + std::abs(mine[2] - here[2]) > 0.05f)
            {
                memcpy(mine, here, sizeof(here));
                n.localMovedAt[index] = now;
            }
            bool stuck = now - n.recordMovedAt[index] >= 1500 && now - n.localMovedAt[index] >= 1500;
            float limit = stuck ? 0.6f : std::max(n.snap, TELEPORT_PAST);
            float dx = here[0] - want[0], dy = here[1] - want[1], dz = here[2] - want[2];
            float* prev = n.lastSnapPos[index];
            bool same = std::abs(prev[0] - want[0]) + std::abs(prev[1] - want[1]) + std::abs(prev[2] - want[2]) < 0.1f;
            if (dx * dx + dy * dy + dz * dz <= limit * limit || now - n.lastSnap[index] < 250 || (same && n.snapRepeats[index] >= 3))
                continue;
            n.lastSnap[index] = now;
            n.snapRepeats[index] = same ? n.snapRepeats[index] + 1 : 1;
            memcpy(prev, want, sizeof(want));
            if (TeleportPlayer(ctx, base, actor, want[0], want[1], want[2]))
            {
                n.teleports++;
                if (mp::Trace())
                    Log("[mp] P%u (slot %u) off by %.2f: to its machine's (%.1f, %.1f, %.1f)", index + 1, slot + 1,
                        std::sqrt(dx * dx + dy * dy + dz * dz), want[0], want[1], want[2]);
            }
        }
    }

    // The players stay together, as the shared co-op camera kept them, each with its own camera. Game
    // thread: where player 1 is and, past LeashUnits() from the middle of the others, the way away from
    // them (for Leash on the input reads); and its own player further than twice that for 1.5 s (a fall,
    // a hit, a jump) goes back next to the teammate in play with the lowest slot (1.2 apart per slot): its
    // machine moves it, the others follow its position. Not while a cutscene or a video plays.
    void UpdateLocalPlayer(PPCContext& ctx, uint8_t* base, Net& n)
    {
        static uint64_t farSince;
        float leash = LeashUnits(), cx = 0, cz = 0, away[2] = {0, 0}, pos[3] = {};
        if (cutscenes::CutscenePlaying())
            n.quietUntil = NowMs() + CUTSCENE_QUIET_MS;
        bool quiet = NowMs() < n.quietUntil;
        uint32_t actor = mp::PlayerOnFoot(0) && !mp::HitpointsHeld(0) && !quiet ? PlayerActor(0) : 0, xf = actor ? LoadBE32(actor + 44) : 0;
        bool inPlay = GuestPointer(xf);
        float distance = 0;
        if (inPlay)
        {
            pos[0] = LoadF(xf + 48), pos[1] = LoadF(xf + 52), pos[2] = LoadF(xf + 56);
            if (leash > 0 && OthersCentre(n, 0, cx, cz))
            {
                float dx = pos[0] - cx, dz = pos[2] - cz;
                distance = std::sqrt(dx * dx + dz * dz);
                if (distance > leash)
                    away[0] = dx / distance, away[1] = dz / distance;
            }
        }
        {
            std::lock_guard<std::mutex> lock(n.padMutex);
            memcpy(n.myPos, pos, sizeof(pos));
            n.myInPlay = inPlay;
            n.awayX = away[0], n.awayZ = away[1];
        }
        uint64_t now = NowMs();
        if (!inPlay || distance <= 2 * leash || cutscenes::CutscenePlaying())
        {
            farSince = 0;
            return;
        }
        if (!farSince)
            farSince = now;
        if (now - farSince < 1500)
            return;
        farSince = 0;
        uint32_t target = MAX_PLAYERS;
        for (uint32_t j = 1; j < n.players && j < MAX_PLAYERS; ++j)
            if (mp::PlayerOnFoot(j) && !mp::HitpointsHeld(j) && (target == MAX_PLAYERS || SlotOf(n.slot, j) < SlotOf(n.slot, target)))
                target = j;
        uint32_t targetActor = target < MAX_PLAYERS ? PlayerActor(target) : 0, txf = targetActor ? LoadBE32(targetActor + 44) : 0;
        if (!GuestPointer(txf))
            return;
        float x = LoadF(txf + 48) + 1.2f * (n.slot + 1), y = LoadF(txf + 52) + 0.5f, z = LoadF(txf + 56) - 1.5f;
        bool moved = mp::TeleportCrash(ctx, base, mp::PlayerCrash(0), x, y, z);
        Log("[mp] too far from the others (%.1f): back next to slot %u at (%.1f, %.1f, %.1f)%s", distance, SlotOf(n.slot, target) + 1,
            x, y, z, moved ? "" : ", not moved");
    }

    // Client: it comes into a level next to the host's player, wherever that one is by then (later than the host, in
    // the middle of the level, back after leaving): the first time both are in play, its own player goes to a
    // place the host's stood on a moment ago. Tried again until it holds. CRASH_MP_JOIN=0 (tests): not.
    constexpr float JOIN_NEAR = 6.0f;

    void Join(PPCContext& ctx, uint8_t* base, Net& n)
    {
        static const bool off = [] {
            const char* e = getenv("CRASH_MP_JOIN");
            return e && !strcmp(e, "0");
        }();
        if (off || n.joined || n.role != Role::Client || !n.myInPlay)
            return;
        uint64_t now = NowMs();
        float host[3], to[3];
        {
            std::lock_guard<std::mutex> lock(n.padMutex);
            if (!n.remoteInPlay[0] || !n.remotePosAt[0] || now - n.remotePosAt[0] > 500 || n.hostTrail.empty())
                return;
            memcpy(host, n.remotePos[0], sizeof(host));
            std::copy(n.hostTrail.back().begin(), n.hostTrail.back().end(), to);
            for (const auto& p : n.hostTrail)  // the nearest of them that is not on top of it
            {
                float d = std::hypot(p[0] - host[0], p[2] - host[2]);
                if (d > 1.2f && d < 4.0f)
                    std::copy(p.begin(), p.end(), to);
            }
        }
        float dx = n.myPos[0] - host[0], dy = n.myPos[1] - host[1], dz = n.myPos[2] - host[2];
        float gap = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (gap <= JOIN_NEAR)
        {
            // Held for a second: the game's own placing at the start of a level comes after the first frames.
            if (!n.joinSince)
                n.joinSince = now;
            // Some levels start both players on the same spot, one inside the other.
            if (gap < 0.6f && n.joinAside < 2 && now - n.joinSince >= 700)
            {
                float side = n.joinAside++ ? -1.4f : 1.4f, fx = 0, fz = 1;
                CameraForward(fx, fz);
                n.joinSince = 0;
                mp::TeleportCrash(ctx, base, mp::PlayerCrash(0), host[0] + fz * side, host[1] + 0.3f, host[2] - fx * side);
                return;
            }
            if (now - n.joinSince >= 1000)
            {
                n.joined = true;
                Log("[mp] joined: %.1f from the host's player", gap);
            }
            return;
        }
        n.joinSince = 0;
        if (now - n.joinAt < 500)
            return;
        n.joinAt = now;
        bool moved = mp::TeleportCrash(ctx, base, mp::PlayerCrash(0), to[0], to[1] + 0.3f, to[2]);
        Log("[mp] join: %.1f from the host's player: to (%.1f, %.1f, %.1f)%s", gap, to[0], to[1], to[2], moved ? "" : ", not moved");
    }

    // The input reads: past the leash, the part of player 1's stick that walks further away from the others
    // is taken out (walking back or along stays). The other machines get the pad as it is here, so they
    // see the same moves.
    void Leash(Net& n, XINPUT_GAMEPAD& pad)
    {
        float ax, az, fx, fz;
        {
            std::lock_guard<std::mutex> lock(n.padMutex);
            ax = n.awayX, az = n.awayZ;
        }
        if ((!ax && !az) || !(pad.sThumbLX || pad.sThumbLY) || !CameraForward(fx, fz))
            return;
        float sx = pad.sThumbLX, sy = pad.sThumbLY;
        float wx = sx * fz + sy * fx, wz = -sx * fx + sy * fz;  // stick.x * right + stick.y * forward
        float out = wx * ax + wz * az;
        if (out <= 0)
            return;
        wx -= out * ax, wz -= out * az;
        pad.sThumbLX = int16_t(std::clamp(wx * fz - wz * fx, -32768.0f, 32767.0f));  // back onto the camera's axes
        pad.sThumbLY = int16_t(std::clamp(wx * fx + wz * fz, -32768.0f, 32767.0f));
    }

    void LocalPad(void* padBytes, bool poll)
    {
        if (!Enabled())
            return;
        Net& n = N();
        if (n.role == Role::None)
            return;
        mp::test::Pad(*static_cast<XINPUT_GAMEPAD*>(padBytes));  // a test's presses work the menus too (level end screens)
        // Only in a level: in the menus the host's title screen would take it as player 1.
        if (!InLevel())
            return;
        Leash(n, *static_cast<XINPUT_GAMEPAD*>(padBytes));
        // The peer runs this player on the same pad; pause stays local (no START / BACK).
        XINPUT_GAMEPAD pad = *static_cast<const XINPUT_GAMEPAD*>(padBytes);
        pad.wButtons &= ~(0x0010 | 0x0020);
        uint64_t now = NowMs();
        // A press is kept from poll to poll until a pad goes out, so a tap shorter than the send interval is not lost.
        n.localPress |= uint16_t(pad.wButtons & ~n.lastPollButtons);
        n.lastPollButtons = pad.wButtons;
        if (!poll)
            return;
        XINPUT_GAMEPAD out = pad;
        out.wButtons |= n.localPress;
        // A change goes out at most every PAD_INTERVAL_MS (60 a second); a pad that is still the same is repeated
        // every 30 ms.
        constexpr uint64_t PAD_INTERVAL_MS = 16;
        bool pending = n.localPress != 0 || memcmp(&pad, &n.lastSentPad, sizeof(pad)) != 0;
        if (now - n.lastPadSend < (pending ? PAD_INTERVAL_MS : 30))
            return;
        if (Trace() && out.wButtons != n.lastSentPad.wButtons)
            Log("[mp] pad out t=%llu buttons %04X", (unsigned long long)now, out.wButtons);
        n.lastSentPad = out;
        n.lastPadSend = now;
        n.localPress = 0;
        std::vector<uint8_t> packet;
        Put32(packet, INPUT_MAGIC);
        Put32(packet, n.slot);
        Put32(packet, uint32_t(++n.sentPadSequence));
        const uint8_t* raw = reinterpret_cast<const uint8_t*>(&out);
        packet.insert(packet.end(), raw, raw + sizeof(pad));
        float forward[2] = {0, 0};
        CameraForward(forward[0], forward[1]);
        float where[3];
        bool inPlay;
        {
            std::lock_guard<std::mutex> lock(n.padMutex);
            memcpy(where, n.myPos, sizeof(where));
            inPlay = n.myInPlay;
        }
        for (float f : {forward[0], forward[1], where[0], where[1], where[2]})
        {
            uint32_t bits;
            memcpy(&bits, &f, 4);
            Put32(packet, bits);
        }
        // The titan this player rides: read on the input thread or the game's, it is only ever a picture of it.
        uint32_t titan = mp::follow::Enabled() ? mp::actions::TitanOf(0) : 0, ride = titan ? LoadBE32(titan + 44) : 0;
        bool riding = titan && LoadBE32(GAME_DATABASE + 24) == titan && GuestPointer(ride);
        if (uint32_t own = !riding && mp::follow::Enabled() ? PlayerActor(0) : 0)
            ride = LoadBE32(own + 44);  // on foot: its own place
        Put32(packet, (inPlay ? 1 : 0) | (riding ? 2 : 0) | (n.level << 8));
        if (GuestPointer(ride))
        {
            Put32(packet, uint32_t(now));
            for (int i = 0; i < 12; ++i)
                Put32(packet, LoadBE32(ride + (i / 3) * 16 + (i % 3) * 4));
        }
        SendToPeers(n, packet.data(), packet.size());

        // Hybrid model (plan step 3/phase 1.2): tick-stamped input bundle over the reliable/unreliable channel.
        if (mp::hybrid::Enabled())
        {
            mp::proto::InputSample sample{};
            sample.tick = uint32_t(n.sentPadSequence);
            sample.buttons = out.wButtons;
            sample.lx = out.sThumbLX;
            sample.ly = out.sThumbLY;
            sample.rx = out.sThumbRX;
            sample.ry = out.sThumbRY;
            std::vector<uint8_t> payload = mp::hybrid::EncodeInputBundle(uint8_t(n.slot), sample.tick, &sample, 1);
            // One sequence/ack state per link: the host numbers each player's packets on that player's own link
            // (Peer(slot)), a client has the single link to the host (State()).
            if (n.role == Role::Host)
            {
                for (uint32_t k = 1; k < n.players; ++k)
                {
                    if (k == n.slot)
                        continue;
                    mp::hybrid::PeerState& ps = mp::hybrid::Peer(k);
                    ps.active = true;
                    std::vector<uint8_t> wire = mp::hybrid::BuildPacket(ps, mp::proto::Channel::Unreliable,
                                                                        mp::proto::Msg::Input, uint8_t(n.slot),
                                                                        sample.tick, payload, now);
                    if (!wire.empty())
                    {
                        SendToSlot(n, k, wire.data(), wire.size());
                        ps.metrics.inputsSent++;
                    }
                }
            }
            else
            {
                mp::hybrid::PeerState& ps = mp::hybrid::State();
                ps.active = true;
                std::vector<uint8_t> wire = mp::hybrid::BuildPacket(ps, mp::proto::Channel::Unreliable,
                                                                    mp::proto::Msg::Input, uint8_t(n.slot),
                                                                    sample.tick, payload, now);
                if (!wire.empty())
                {
                    SendToPeers(n, wire.data(), wire.size());
                    ps.metrics.inputsSent++;
                }
            }
        }
    }

    // A remote player's copy here more than STEER_FROM off (on the ground) from where its machine has it, and
    // up to TELEPORT_PAST: a walk there, as a world stick (x, z; full = 32767), slower close to it. Its
    // machine's position comes with its pad (n.remotePos); padMutex held.
    bool Steer(Net& n, uint32_t slot, uint32_t index, float out[2])
    {
        uint64_t at = n.remotePosAt[slot];
        if (!n.remoteInPlay[slot] || !at || NowMs() - at > 1000 || !mp::PlayerOnFoot(index) || mp::HitpointsHeld(index) ||
            cutscenes::CutscenePlaying() || NowMs() < n.quietUntil)
            return false;
        uint32_t actor = PlayerActor(index), xf = actor ? LoadBE32(actor + 44) : 0;
        if (!GuestPointer(xf) || FollowsPlayer(n, index))
            return false;
        float dx = n.remotePos[slot][0] - LoadF(xf + 48), dz = n.remotePos[slot][2] - LoadF(xf + 56);
        float d = std::sqrt(dx * dx + dz * dz);
        if (d <= STEER_FROM || d > TELEPORT_PAST)
            return false;
        float speed = std::clamp(d / 1.5f, 0.4f, 1.0f) * 32767.0f;
        out[0] = dx / d * speed, out[1] = dz / d * speed;
        return true;
    }

    bool RemotePad(uint32_t user, void* pad)
    {
        if (!Enabled())
            return false;
        Net& n = N();
        // Players 2-8 are shown on foot at the start (mp_players.cpp): controller `user` stays plugged in,
        // on the pad of the slot it plays; a player that went quiet leaves its Crash standing.
        if (n.role == Role::None || user == 0 || user >= n.players || !InLevel())
            return false;
        uint32_t slot = SlotOf(n.slot, user);
        XINPUT_GAMEPAD& game = *static_cast<XINPUT_GAMEPAD*>(pad);
        game = {};
        // A menu over the level here (this machine's pause, a tutorial): the frontend takes any controller's
        // buttons, so the remote players' stay off it (their Crashes stand until it closes).
        if (input::pc::InMenus())
        {
            // Presses made meanwhile (a remote player closing its own menu) are not played back when this one closes.
            std::lock_guard<std::mutex> lock(n.padMutex);
            if (slot < mp::MAX_PLAYERS)
                n.remotePress[slot] = 0;
            return true;
        }
        {
            std::lock_guard<std::mutex> lock(n.padMutex);
            if (n.remotePadAt[slot] && NowMs() - n.remotePadAt[slot] <= 2000)
            {
                memcpy(pad, &n.remotePad[slot], sizeof(XINPUT_GAMEPAD));
                game.wButtons |= n.remotePress[slot];  // presses that came and went since the last frame
            }
            n.remotePress[slot] = 0;
            // The left stick as the sender meant it in the world: from its camera's axes to this one's.
            float fx = n.remoteForward[slot][0], fz = n.remoteForward[slot][1], gx = 0, gz = 0;
            bool camera = CameraForward(gx, gz);
            float wx = 0, wz = 0;
            if ((fx || fz) && camera && (game.sThumbLX || game.sThumbLY))
            {
                float sx = game.sThumbLX, sy = game.sThumbLY;
                wx = sx * fz + sy * fx, wz = -sx * fx + sy * fz;  // stick.x * right + stick.y * forward
            }
            // Off from where its machine has it: the stick walks it there (Steer), no teleport (CorrectRemotePlayers).
            float steer[2];
            bool steering = camera && Steer(n, slot, user, steer);
            if (steering)
            {
                bool idle = !wx && !wz;
                wx = idle ? steer[0] : wx + steer[0] * 0.5f, wz = idle ? steer[1] : wz + steer[1] * 0.5f;
                if (float length = std::sqrt(wx * wx + wz * wz); length > 32767.0f)
                    wx *= 32767.0f / length, wz *= 32767.0f / length;
            }
            if (wx || wz)
            {
                float sx = game.sThumbLX, sy = game.sThumbLY;
                float rx = wx * gz - wz * gx, ry = wx * gx + wz * gz;   // onto this camera's right / forward
                game.sThumbLX = int16_t(std::clamp(rx, -32768.0f, 32767.0f));
                game.sThumbLY = int16_t(std::clamp(ry, -32768.0f, 32767.0f));
                static uint64_t traced[MAX_PLAYERS];
                if (Trace() && NowMs() - traced[slot] >= 400)
                {
                    traced[slot] = NowMs();
                    Log("[mp] stick slot %u: (%.0f, %.0f) camera (%.2f, %.2f) -> (%d, %d) camera (%.2f, %.2f)", slot + 1, sx, sy,
                        fx, fz, game.sThumbLX, game.sThumbLY, gx, gz);
                }
            }
        }
        return true;
    }

    // The gameplay camera frames the actors with a registered CCameraInterestBehaviour (vtable 0x8200DB6C;
    // vf11 = SetEnabled -> sub_820E10E8 adds it to the CCameraManager, manager 4, with sub_821B2830 and
    // removes it with sub_821B2950; +0x3C bit 0x40 = registered, +0x38 its id). Every Crash is one, so all
    // machines framed the whole group the same way, as the shared co-op camera does. Online each machine has
    // its own screen: the remote players' interests are taken out (again after a show turns them back on).
    void LocalCamera(PPCContext& ctx, uint8_t* base, Net& n)
    {
        constexpr uint32_t INTEREST_VTABLE = 0x8200DB6C;
        uint32_t cameras = LoadBE32(0x824A7A24 + 28 + 4 * 4);
        if (!GuestPointer(cameras))
            return;
        for (uint32_t i = 1; i < MAX_PLAYERS; ++i)
        {
            uint32_t actor = PlayerActor(i), controller = actor ? LoadBE32(actor + 0x1C) : 0;
            if (!GuestPointer(controller))
                continue;
            uint32_t& interest = n.interests[i];
            if (!GuestPointer(interest) || LoadBE32(interest) != INTEREST_VTABLE || LoadBE32(interest + BEHAVIOUR_ACTOR) != actor)
            {
                interest = 0;
                for (uint32_t o = 0; o < 0x400 && !interest; o += 4)
                    if (uint32_t b = LoadBE32(controller + o); GuestPointer(b) && LoadBE32(b) == INTEREST_VTABLE &&
                                                              LoadBE32(b + BEHAVIOUR_ACTOR) == actor)
                        interest = b;
                if (!interest)
                    continue;
            }
            uint8_t* flags = g_memory.Translate(interest + 0x3C);
            if (!(*flags & 0x40))
                continue;
            PPCContext call = ctx;
            call.r3.u64 = cameras;
            call.r4.u64 = LoadBE32(interest + 0x38);
            call.r5.u64 = actor;
            call.r6.u64 = interest;
            sub_821B2950(call, base);
            *flags &= ~0x40;
            if (mp::Trace())
                Log("[mp] camera: player %u no longer framed here", i + 1);
        }
    }

    // Client: a level change the host made on its own (not by the story, which both machines run): after a while in a
    // level the host is not in, load the host's. CRASH_MP_LEVEL_FOLLOW=0 turns it off.
    void FollowHostLevel(PPCContext& ctx, uint8_t* base, Net& n, bool inLevel)
    {
        static const bool off = [] {
            const char* e = getenv("CRASH_MP_LEVEL_FOLLOW");
            return e && !strcmp(e, "0");
        }();
        uint64_t now = mp::NowMs();
        if (off || !inLevel || mp::menu::AtLevelEnd() || !Elsewhere(n, n.hostLevel) || now - n.hostLevelAt > 1000)
        {
            n.elsewhereSince = 0;
            return;
        }
        if (!n.elsewhereSince)
            n.elsewhereSince = now;
        if (now - n.elsewhereSince < FOLLOW_LEVEL_MS)
            return;
        n.elsewhereSince = 0;
        Log("[mp] net: the host is in level %u, here %u: loading the host's", n.hostLevel - 1, n.level - 1);
        std::string code = "local u = getobj(':UberManager') u:SetLevelIndex(" + std::to_string(n.hostLevel - 1) + ") u:ForceReload()";
        PPCContext call = ctx;
        dev::RunLua(call, base, code.c_str(), "mp_level");
    }

    // A new level: nothing of the last one's actors, players or corrections is kept.
    void NewLevel(Net& n)
    {
        n.sent.clear();
        n.latest.clear();
        n.local.clear();
        n.damageables.clear();
        n.physics.clear();
        n.characterSnapAt.clear();
        n.shown.clear();
        n.mojoSent[0] = n.mojoSent[1] = 0;
        n.mojoTotalAt = 0;
        n.hostMojoKnown = false;
        n.levelDigests = 0;
        n.movedFor.clear();
        n.digest.ready = false;  // a digest of the last level is not this one's
        n.motion.clear();
        n.lastHit.clear();
        n.pickups.clear();  // a pickup of the last level is not this one's (cases 11, 12)
        n.reactions.clear();
        std::fill(std::begin(n.playedHere), std::end(n.playedHere), false);
        mp::tether::Reset();
        mp::actions::Reaction = mp::Reacted;
        n.changedAt.clear();
        n.joined = false;
        n.joinAt = n.joinSince = 0;
        n.joinAside = 0;
        {
            std::lock_guard<std::mutex> lock(n.padMutex);
            n.hostTrail.clear();
            memset(n.riding, 0, sizeof(n.riding));
            memset(n.remoteInPlay, 0, sizeof(n.remoteInPlay));  // where they were in the last level
        }
        mp::follow::Reset();
        n.goneAt.clear();
        n.diedHere.clear();
        n.forgetNext.clear();
        n.lastSequence = 0;
        n.level = LoadBE32(LEVEL_MANAGERS + LEVEL_INDEX) + 1;
        n.elsewhereSince = 0;
        mp::actions::Reset();
        mp::drops::NewLevel(n.level);
        mp::movers::NewLevel(n.level);
        memset(n.lookDone, 0, sizeof(n.lookDone));
        memset(n.interests, 0, sizeof(n.interests));
        memset(n.lastSnap, 0, sizeof(n.lastSnap));
        memset(n.snapRepeats, 0, sizeof(n.snapRepeats));
        mp::OwnCrashNewLevel();
        Log("[mp] net: level up as %s, player %u of %u", n.role == Role::Host ? "host" : "client", n.slot + 1, n.players);
    }

    void LevelUnloading() { g_unloading = true; }

    void LevelLoaded()
    {
        g_unloading = false;
        g_levelSerial++;
        N().hostHad.clear();
        N().pickups.clear();  // the last level's pending pickups (cases 11, 12)
        g_alias.clear();
        mp::drops::Reloaded();  // cases 5, 6: the drop table starts again
        mp::movers::Reloaded();
        objectives::LevelLoaded();
        test::LevelLoaded();
    }

    // The client's enemies where they were put this frame, again: the physics step comes after the actor update and
    // puts each one back where this machine's AI took it, which is what was drawn (moving its own way and jumping to
    // the host's every CHARACTER_SNAP). The stream manager's update comes after it and before the picture.
    // CRASH_MP_CHARACTER_LATE=0 (tests): not.
    void PlaceAgain(uint8_t* base, Net& n)
    {
        static const bool off = [] {
            const char* e = getenv("CRASH_MP_CHARACTER_LATE");
            return e && !strcmp(e, "0");
        }();
        if (off || n.role != Role::Client || n.shown.empty())
            return;
        for (uint32_t actor : Actors())
        {
            auto it = n.shown.find(NameOf(actor));
            if (it == n.shown.end() || !it->second.placed)
                continue;
            Shown& s = it->second;
            s.placed = false;
            uint32_t xform = LoadBE32(actor + 44);
            if (!xform)
                continue;
            for (int c = 0; c < 3; ++c)
                s.body[c] = LoadF(xform + 48 + c * 4);
            s.hasBody = true;
            for (int row = 0; row < 3; ++row)
                for (int c = 0; c < 3; ++c)
                    StoreF(xform + row * 16 + c * 4, s.axes[row * 3 + c]);
            for (int c = 0; c < 3; ++c)
                StoreF(xform + 48 + c * 4, s.pos[c]);
        }
    }

    void NetTick(PPCContext& ctx, uint8_t* base)
    {
        Net& n = N();
        mp::watch::Begin(base);
        PlaceAgain(base, n);
        mp::follow::Finish(ctx, base);
        if (n.newSession.exchange(false))
        {
            for (uint32_t i = 0; i < mp::MAX_PLAYERS; ++i)
                Events(i).Reset(), mp::actions::PlayerLeft(i);
            mp::objectives::SessionChanged();
            mp::drops::SessionReset();
            mp::movers::SessionReset();
            n.goneAt.clear();
            n.diedHere.clear();
            n.forgetNext.clear();
            n.hostHad.clear();
            g_alias.clear();
            n.gone = 0;
            n.hostMojoKnown = false;
            n.mojoSent[0] = n.mojoSent[1] = 0;
            n.mojoTotalAt = 0;
        }
        bool inLevel = InLevel();
        if (inLevel != n.wasInLevel)
        {
            n.wasInLevel = inLevel;
            if (inLevel && n.role != Role::None)
                NewLevel(n);
        }
        if (n.role != Role::None && inLevel)
        {
            FixLooks(ctx, base, n, n.players);
            LocalCamera(ctx, base, n);
            DepartedPlayers(ctx, base, n);
            if (n.role == Role::Host)
                GatePlayers(ctx, base, n);
            else
                KeepTogether(ctx, base, n);
            mp::powerup::Tick(ctx, base, PowerupRoute(n));
            UpdateLocalPlayer(ctx, base, n);
            Join(ctx, base, n);
            CorrectRemotePlayers(ctx, base, n);
        }
        else if (inLevel && mp::Players() > 2)
            FixLooks(ctx, base, n, mp::Players());
        if (n.role == Role::Host)
            HostTick(ctx, base, n);
        else if (n.role == Role::Client)
        {
            ClientReceive(n);
            FollowHostLevel(ctx, base, n, inLevel);
            if (inLevel && mp::hybrid::Enabled() && DigestMs())
                CompareDigest(ctx, base, n);
            // No world digest accepted for DIGEST_STALL_MS during a level: logged once (always on), and again when they
            // resume. The clock starts at the level's entry.
            constexpr uint64_t DIGEST_STALL_MS = 5000;
            uint64_t tickNow = mp::NowMs();
            if (!inLevel || !mp::hybrid::Enabled() || !DigestMs())
            {
                n.digestAt = tickNow;
                n.digestStalled = false;
            }
            else if (!n.digestStalled && tickNow - n.digestAt > DIGEST_STALL_MS)
            {
                n.digestStalled = true;
                Log("[mp][world] no world digest from the host for %llu ms (last tick %u)",
                    (unsigned long long)(tickNow - n.digestAt), n.digest.tick);
            }
        }
        if (n.role != Role::None && inLevel)
        {
            mp::actions::Apply(ctx, base, { [](uint64_t name) {
                                               for (uint32_t actor : Actors())
                                                   if (NameOf(actor) == name)
                                                       return actor;
                                               return 0u;
                                           },
                                           [&n](uint32_t actor) { return FindJacking(n, actor); },
                                           [&n, &ctx, base](uint32_t titan) { ApplyStun(ctx, base, n, titan, 0.0f); } });
            if (std::vector<uint8_t> actions = mp::actions::Packet(n.slot); !actions.empty())
                SendToPeers(n, actions.data(), actions.size());
        }

        if (n.role != Role::None)
        {
            TestHit(ctx, base, n);
            ApplyMojo(ctx, base, n);
            mp::test::Tick(ctx, base);
            mp::objectives::Tick();
            SettleStuns(ctx, base, n);
            SendEvents(n);
        }

        // Hybrid channel maintenance: resend reliable packets, log metrics.
        if (mp::hybrid::Enabled() && n.role != Role::None)
        {
            // The host's links are Peer(1..): Peer(0) is only the client's link to the host.
            for (uint32_t peer = n.role == Role::Host ? 1u : 0u; peer < n.players; ++peer)
            {
                mp::hybrid::PeerState& ps = mp::hybrid::Peer(peer);
                if (!ps.active)
                    continue;
                std::vector<std::vector<uint8_t>> resends;
                ps.channel.CollectResends(mp::NowMs(), resends);
                for (const auto& r : resends)
                {
                    if (n.role == Role::Host)
                        SendToSlot(n, peer, r.data(), r.size());
                    else
                        SendToPeers(n, r.data(), r.size()); // client -> host
                }
                mp::hybrid::MaybeLogMetrics(ps, mp::NowMs());
            }
        }
        mp::watch::End(ctx, base);  // last: the transforms are now what is drawn
    }
}

// CStatsManager::IncrementValueInt(stat, amount).
PPC_FUNC(sub_82248F88)
{
    uint32_t stat = ctx.r4.u32, amount = ctx.r5.u32;
    if ((stat == STAT_MOJO || stat == STAT_FAKE_MOJO) && amount && mp::Online())
    {
        // The total is the host's: a client does not add its own amounts once the host's total is known (ApplyMojo
        // sets it). Adding them first showed more than the host until the next correction.
        Net& n = N();
        if (mp::Trace())
            Log("[mp][mojo] stat %u: +%u here", stat, amount);
        if (n.role == Role::Client && n.hostMojoKnown)
            return;
    }
    __imp__sub_82248F88(ctx, base);
}

// The test director's view and actions (mp_test.h).
namespace mp::testapi
{
    std::vector<Actor> Actors(PPCContext&, uint8_t*)
    {
        Net& n = N();
        std::vector<Actor> out;
        for (uint32_t actor : ::Actors())
        {
            Actor a;
            a.actor = actor;
            a.name = NameOf(actor);
            a.raw = RawName(actor);
            uint32_t controller = LoadBE32(actor + 0x1C), xf = LoadBE32(actor + 44);
            a.kind = GuestPointer(controller) ? LoadBE32(controller) : 0;
            if (GuestPointer(xf))
                for (int i = 0; i < 3; ++i)
                    a.pos[i] = LoadF(xf + 48 + i * 4);
            if (uint32_t d = FindDamageable(n, actor))
                a.hitpoints = LoadF(LoadBE32(d + DAMAGEABLE_HITPOINTS));
            out.push_back(a);
        }
        return out;
    }

    uint32_t Slot() { return N().slot; }

    std::vector<std::pair<uint32_t, uint64_t>> Names()
    {
        std::vector<std::pair<uint32_t, uint64_t>> out;
        for (uint32_t actor : ::Actors())
            out.emplace_back(actor, NameOf(actor));
        return out;
    }


    // CStatsManager's integers of the current game: *(this + 4 * (stat + 114)).
    std::vector<uint32_t> Stats(PPCContext& ctx, uint8_t* base)
    {
        std::vector<uint32_t> out;
        if (uint32_t stats = StatsManager(ctx, base))
            for (uint32_t i = 0; i < STATS; ++i)
                out.push_back(LoadBE32(stats + 4 * (i + 114)));
        return out;
    }

    uint32_t PlayerActor(uint32_t slot) { return ::PlayerActor(LocalIndex(N().slot, slot)); }

    bool Damage(PPCContext& ctx, uint8_t* base, uint32_t actor, float amount)
    {
        Net& n = N();
        uint32_t d = FindDamageable(n, actor);
        float hitpoints = d ? LoadF(LoadBE32(d + DAMAGEABLE_HITPOINTS)) : 0.0f;
        if (hitpoints <= 0)
            return false;
        LandHit(ctx, base, d, -double(amount > 0 ? amount : hitpoints), ::PlayerActor(0));
        return true;
    }

    bool Stun(PPCContext& ctx, uint8_t* base, uint32_t actor)
    {
        uint32_t jacking = FindJacking(N(), actor);
        if (!jacking)
            return false;
        PPCContext call = ctx;
        call.r3.u64 = jacking;
        call.f1.f64 = -double(LoadF(LoadBE32(jacking + JACKING_STAMINA)));
        sub_8211FD78(call, base);
        return true;
    }

    bool Teleport(PPCContext& ctx, uint8_t* base, float x, float y, float z)
    {
        return mp::TeleportCrash(ctx, base, mp::PlayerCrash(0), x, y, z);
    }

    bool StickTo(float x, float z, float& lx, float& ly)
    {
        float fx, fz;
        if (!CameraForward(fx, fz))
            return false;
        lx = std::clamp(x * fz - z * fx, -1.0f, 1.0f), ly = std::clamp(x * fx + z * fz, -1.0f, 1.0f);
        return true;
    }

    bool Stunned(uint32_t actor)
    {
        uint32_t jacking = FindJacking(N(), actor);
        return jacking && LoadBE32(jacking + JACKING_STATE) == 2;
    }

    bool OnFoot(uint32_t slot) { return mp::PlayerOnFoot(LocalIndex(N().slot, slot)); }

    bool Out(uint32_t slot) { return mp::HitpointsHeld(LocalIndex(N().slot, slot)); }

    // CGameDatabase +24 / +28: the titan P1 / P2 rides.
    uint64_t Riding(uint32_t slot)
    {
        uint32_t index = LocalIndex(N().slot, slot);
        uint32_t titan = index < 2 ? LoadBE32(GAME_DATABASE + 24 + index * 4) : 0;
        return GuestPointer(titan) ? NameOf(titan) : 0;
    }
}

static void MeasureMotion(uint8_t* base, Net& n)
{
    uint64_t now = mp::NowMs();
    auto measure = [&](uint32_t actor, Evenness& out) {
        uint32_t xform = LoadBE32(actor + 44);
        if (!xform)
            return;
        uint64_t name = NameOf(actor);
        Motion& m = n.motion[name];
        float dt = m.at ? float(now - m.at) : 0.0f, farSq = 0, uneven = 0, moved = 0;
        bool fresh = !m.at || dt > 100 || dt <= 0;
        for (int i = 0; i < 3; ++i)
        {
            float here = LoadF(xform + 48 + i * 4);
            float step = fresh ? 0.0f : here - m.pos[i];
            float expected = !fresh && m.dt > 0 ? m.step[i] * dt / m.dt : 0.0f;
            farSq += step * step;
            uneven += (step - expected) * (step - expected);
            moved += step * step + m.step[i] * m.step[i];
            m.step[i] = step;
            m.pos[i] = here;
        }
        // Something put it elsewhere after the host's place was written last frame.
        if (auto it = n.shown.find(name); it != n.shown.end() && !fresh)
        {
            float off = 0;
            for (int i = 0; i < 3; ++i)
                off += (m.pos[i] - it->second.pos[i]) * (m.pos[i] - it->second.pos[i]);
            out.overwritten += off > ROUGH * ROUGH;
        }
        m.dt = fresh ? 0.0f : dt;
        m.at = now;
        if (!fresh && moved > 0.005f * 0.005f && farSq < SMOOTH_PAST * SMOOTH_PAST)
        {
            out.moving++;
            out.uneven += uneven > ROUGH * ROUGH;
        }
    };
    for (uint32_t actor : Actors())
        if (IsCharacter(actor))
            measure(actor, n.enemyMotion);
    for (uint32_t i = 1; i < n.players; ++i)
        if (uint32_t actor = PlayerActor(i))
            measure(actor, n.playerMotion);
    if (now - n.lastMotionLog >= 5000)
    {
        n.lastMotionLog = now;
        Log("[mp] motion: enemies %llu of %llu uneven, %llu overwritten; other players %llu of %llu uneven",
            (unsigned long long)n.enemyMotion.uneven, (unsigned long long)n.enemyMotion.moving,
            (unsigned long long)n.enemyMotion.overwritten, (unsigned long long)n.playerMotion.uneven,
            (unsigned long long)n.playerMotion.moving);
        n.enemyMotion = n.playerMotion = {};
    }
}

// CRASH_MP_NPC_TRACE: each enemy's state every 100 ms.
static void TraceNpcs(Net& n)
{
    static const bool on = getenv("CRASH_MP_NPC_TRACE") != nullptr;
    static uint64_t last = 0;
    uint64_t now = mp::NowMs();
    if (!on || now - last < 100)
        return;
    last = now;
    for (uint32_t actor : Actors())
    {
        uint32_t controller = LoadBE32(actor + 0x1C), xf = LoadBE32(actor + 44);
        if ((!IsCharacter(actor) && !IsAccessory(actor)) || !GuestPointer(xf))
            continue;
        uint32_t physics = FindPhysics(n, actor);
        bool accessory = IsAccessory(actor);
        if (accessory)
        {
            uint32_t owner = 0, attached = 0;
            for (uint32_t o = 0; o < 0x400; o += 4)
                if (uint32_t b = LoadBE32(controller + o); GuestPointer(b) && LoadBE32(b) == 0x8200FCFC && LoadBE32(b + 28) == actor)
                {
                    owner = LoadBE32(b + 44), attached = *g_memory.Translate(b + 60);
                    break;
                }
            uint32_t of = GuestPointer(owner) && LoadBE32(owner) == CACTOR_VTABLE ? LoadBE32(owner + 44) : 0;
            Log("[wear] t=%llu %08X on %08X attached %02X offset (%.2f, %.2f, %.2f)", (unsigned long long)now, uint32_t(NameOf(actor)),
                of ? uint32_t(NameOf(owner)) : 0, attached, of ? LoadF(xf + 48) - LoadF(of + 48) : 0.0f,
                of ? LoadF(xf + 52) - LoadF(of + 52) : 0.0f, of ? LoadF(xf + 56) - LoadF(of + 56) : 0.0f);
        }
        Log("[npcs] t=%llu %08X %s (%.2f, %.2f, %.2f) f(%.2f, %.2f) act %02X npc %02X target %08X phys %02X%02X v %.2f body %.2f,%.2f,%.2f col %08X",
            (unsigned long long)now, uint32_t(NameOf(actor)), accessory ? "acc" : "npc", LoadF(xf + 48), LoadF(xf + 52), LoadF(xf + 56),
            LoadF(xf + 32), LoadF(xf + 40), *g_memory.Translate(actor + 52), accessory ? 0 : *g_memory.Translate(controller + 320),
            accessory ? 0 : LoadBE32(controller + 192), physics ? *g_memory.Translate(physics + 244) : 0,
            physics ? *g_memory.Translate(physics + 245) : 0, physics ? LoadF(LoadBE32(physics + 48)) : 0.0f,
            physics ? LoadF(physics + 148) : 0.0f, physics ? LoadF(physics + 152) : 0.0f, physics ? LoadF(physics + 156) : 0.0f,
            physics ? LoadBE32(physics + 84) : 0);
    }
}

namespace
{
    // Client: a drop goes onto a player's place (its touch counts there), and a drop that lost its race is cut from
    // its flight the way a collectable the host lacks is (ApplyRemovals, which sends nothing when it deletes it).
    bool BringDrop(PPCContext& ctx, uint8_t* base, uint64_t name, uint32_t index)
    {
        uint32_t found = 0;
        for (uint32_t actor : Actors())
            if (NameOf(actor) == name)
            {
                found = actor;
                break;
            }
        uint32_t player = PlayerActor(index);
        uint32_t at = player ? LoadBE32(player + 44) : 0;
        if (!found || !GuestPointer(at))
            return false;
        MoveOnto(ctx, base, N(), found, at);
        return true;
    }

    void RemoveDrop(uint64_t name)
    {
        Net& n = N();
        n.absentFor[name] = REMOVE_AFTER;
        n.pendingRemove.push_back(name);
    }

    // Client: a drop goes to a place through its physics (or its transform), as MoveCollectables puts one.
    bool PlaceDrop(PPCContext& ctx, uint8_t* base, uint64_t name, float x, float y, float z)
    {
        for (uint32_t actor : Actors())
            if (NameOf(actor) == name)
            {
                if (uint32_t physics = FindPhysics(N(), actor))
                    TeleportPhysics(ctx, base, physics, x, y, z);
                else if (uint32_t xf = LoadBE32(actor + 44); GuestPointer(xf))
                {
                    StoreF(xf + 48, x);
                    StoreF(xf + 52, y);
                    StoreF(xf + 56, z);
                }
                return true;
            }
        return false;
    }

    mp::drops::Link DropsLink(Net& n)
    {
        mp::drops::Link link;
        link.host = n.role == Role::Host;
        link.client = n.role == Role::Client;
        link.players = n.players;
        link.mySlot = n.slot;
        link.level = n.level;
        link.elsewhere = link.client && Elsewhere(n, n.hostLevel);
        {
            std::lock_guard<std::mutex> lock(n.padMutex);
            for (uint32_t slot = 0; slot < mp::MAX_PLAYERS && slot < 32; ++slot)
            {
                if (n.remoteInPlay[slot])
                    link.inPlay |= 1u << slot;
                if (n.level && n.peerLevel[slot] == n.level)
                    link.here |= 1u << slot;
            }
        }
        link.actors = &Actors;
        link.name = &NameOf;
        link.playerActor = &PlayerActor;
        link.bring = &BringDrop;
        link.remove = &RemoveDrop;
        link.place = &PlaceDrop;
        return link;
    }

    mp::movers::Link MoversLink(Net& n)
    {
        mp::movers::Link link;
        link.host = n.role == Role::Host;
        link.client = n.role == Role::Client;
        link.players = n.players;
        link.mySlot = n.slot;
        link.level = n.level;
        {
            std::lock_guard<std::mutex> lock(n.padMutex);
            for (uint32_t slot = 0; slot < mp::MAX_PLAYERS && slot < 32; ++slot)
                if (n.remoteInPlay[slot])
                    link.inPlay |= 1u << slot;
        }
        link.name = &NameOf;
        return link;
    }
}

// CPathFollowingBehaviour's update (the moving pieces): this = r3, the actor = r4, f1 = the time step.
extern "C" PPC_FUNC(__imp__sub_8212B080);
PPC_FUNC(sub_8212B080)
{
    if (!mp::movers::Enabled() || !mp::Enabled() || N().role == Role::None || !mp::InLevel())
    {
        __imp__sub_8212B080(ctx, base);
        return;
    }
    uint32_t self = ctx.r3.u32, actor = ctx.r4.u32;
    mp::movers::Link link = MoversLink(N());
    mp::movers::Before(ctx, base, link, self, actor);
    __imp__sub_8212B080(ctx, base);
    mp::movers::After(base, link, self, actor);
}

// CActorManager::vf10: the actors' update; on a client the host's transforms go in right after it.
PPC_FUNC(sub_82092668)
{
    if (mp::Enabled() && mp::Trace() && N().role != Role::None)
    {
        MeasureMotion(base, N());
        TraceNpcs(N());
    }
    __imp__sub_82092668(ctx, base);
    if (!mp::Enabled() || N().role == Role::None)
        return;
    mp::follow::ClearTargets();
    if (N().role == Role::Client)
        ClientApply(ctx, base, N());
    if (mp::follow::Enabled() && mp::InLevel())
        FollowPlayers(N()), FollowRiders(N());
    if (N().role == Role::Client)
        ApplyRemovals(ctx, base, N());
    if (mp::InLevel())
        mp::drops::Tick(ctx, base, DropsLink(N()));
    if (mp::InLevel())
        mp::movers::Tick(MoversLink(N()));
}

// CAIManager::vf10 / CObjectiveManager::vf10: skipped on a client with CRASH_MP_SUPPRESS, once its
// level is up (player 1 spawned by the level's own objectives, the host already sending).
static bool ClientSuppresses(bool what)
{
    return what && mp::Enabled() && N().role == Role::Client && !N().latest.empty() && !mp::PlayerActors().empty();
}

PPC_FUNC(sub_82099058)
{
    if (ClientSuppresses(N().suppressAi))
        return;
    __imp__sub_82099058(ctx, base);
}

PPC_FUNC(sub_8220AC38)
{
    if (ClientSuppresses(N().suppressObjectives))
        return;
    if (mp::Online())
        SpawnNames(ctx, base);
    __imp__sub_8220AC38(ctx, base);
}

// CCharacterObject::~CCharacterObject (r3 = the drawable): its own jacked palette back before it
// releases its palettes (ReplacedPalettes).
PPC_FUNC(sub_822210E0)
{
    uint32_t drawable = ctx.r3.u32;
    auto& replaced = ReplacedPalettes();
    if (auto it = replaced.find(drawable); it != replaced.end())
    {
        StoreBE32(it->second.first, it->second.second);
        replaced.erase(it);
    }
    mp::colors::Forget(drawable);
    __imp__sub_822210E0(ctx, base);
}

namespace mp::net
{
    bool Open(int port)
    {
        Net& n = N();
        if (n.sock != INVALID_SOCKET)
            return true;
        if (!OpenSocket(n, port))
            return false;
        Log("[mp] net: UDP socket on port %d", n.localPort);
        return true;
    }

    void Close()
    {
        Net& n = N();
        if (n.sock == INVALID_SOCKET)
            return;
        n.ioRun = false;
        if (n.io.joinable())
            n.io.join();
        CloseSocket(n.sock);
        n.sock = INVALID_SOCKET;
        n.role = ::Role::None;
        {
            std::lock_guard<std::mutex> lock(n.queueMutex);
            n.queue.clear();
        }
        Log("[mp] net: socket closed");
    }

    bool IsOpen() { return N().sock != INVALID_SOCKET; }
    int LocalPort() { return N().localPort; }

    void SetRole(Role role, uint32_t slot, uint32_t players, uint32_t hostIp, int hostPort)
    {
        Net& n = N();
        std::lock_guard<std::mutex> lock(n.padMutex);
        ::Role was = n.role;
        n.role = role == Role::Host ? ::Role::Host : role == Role::Client ? ::Role::Client : ::Role::None;
        bool changed = was != n.role || n.slot != slot || n.players != players;
        n.slot = slot;
        n.players = std::clamp<uint32_t>(players, 1, MAX_PLAYERS);
        if (changed)
            n.newSession = true;
        if (n.role != ::Role::Host)
            memset(n.lobbyClient, 0, sizeof(n.lobbyClient));
        if (role == Role::Client)
        {
            n.peer = {};
            n.peer.sin_family = AF_INET;
            n.peer.sin_addr.s_addr = htonl(hostIp);
            n.peer.sin_port = htons(uint16_t(hostPort));
        }
        if (changed)
            Log("[mp] net: %s, player %u of %u", n.role == ::Role::Host ? "host" : n.role == ::Role::Client ? "client" : "no role",
                slot + 1, n.players);
    }

    void SetClientAddress(uint32_t slot, uint32_t ip, int port)
    {
        Net& n = N();
        if (slot == 0 || slot >= MAX_PLAYERS)
            return;
        std::lock_guard<std::mutex> lock(n.padMutex);
        n.clients[slot] = {};
        n.clients[slot].sin_family = AF_INET;
        n.clients[slot].sin_addr.s_addr = htonl(ip);
        n.clients[slot].sin_port = htons(uint16_t(port));
        n.lobbyClient[slot] = true;
    }

    void SendToDirect(uint32_t ip, int port, const void* data, size_t size)
    {
        Net& n = N();
        if (n.sock == INVALID_SOCKET)
            return;
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_addr.s_addr = htonl(ip);
        to.sin_port = htons(uint16_t(port));
        SendRaw(n, to, data, size);
    }

    void SendTo(uint32_t ip, int port, const void* data, size_t size)
    {
        Net& n = N();
        if (n.sock == INVALID_SOCKET)
            return;
        if (n.useRelay)
        {
            SendRelay(n, RELAY_DATA, data, size);
            return;
        }
        SendToDirect(ip, port, data, size);
    }

    void Broadcast(int port, const void* data, size_t size)
    {
        Net& n = N();
        if (n.useRelay)
            return;  // no LAN broadcast through a relay
        SendToDirect(0xFFFFFFFFu, port, data, size);
    }

    void SetRelay(uint32_t ip, int port, uint32_t room)
    {
        Net& n = N();
        std::lock_guard<std::mutex> lock(n.padMutex);
        n.relay = {};
        n.relay.sin_family = AF_INET;
        n.relay.sin_addr.s_addr = htonl(ip);
        n.relay.sin_port = htons(uint16_t(port));
        n.relayRoom = room;
        n.useRelay = ip && port && room;
        n.lastRelayKeepalive = 0;
        if (n.useRelay)
            Log("[mp] relay: %u.%u.%u.%u:%d room %u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255, port, room);
    }

    void ClearRelay()
    {
        Net& n = N();
        std::lock_guard<std::mutex> lock(n.padMutex);
        n.useRelay = false;
        n.relayRoom = 0;
        n.lastRelayKeepalive = 0;
    }

    int HostOtherLevel()
    {
        const ::Net& n = N();
        bool other = n.role == ::Role::Client && n.hostLevel && n.level && n.hostLevel != n.level &&
                     mp::NowMs() - n.hostLevelAt <= 1000;
        return other ? int(n.hostLevel - 1) : -1;
    }

    Role GameRole()
    {
        ::Role role = N().role;
        return role == ::Role::Host ? Role::Host : role == ::Role::Client ? Role::Client : Role::None;
    }

    void SendEvent(uint32_t slot, uint8_t type, const void* data, size_t size)
    {
        if (slot < MAX_PLAYERS)
            Events(slot).Send(type, data, size);
    }

    void ActorDeleted(uint8_t* base, uint32_t actor)
    {
        Net& n = N();
        if (n.role == ::Role::None || LoadBE32(actor) != CACTOR_VTABLE)
            return;
        mp::follow::Forget(actor);
        n.lastHit.erase(actor);
        mp::actions::Forget(actor);
        uint32_t controller = LoadBE32(actor + 0x1C);
        if (!GuestPointer(controller))
            return;
        if (n.role == ::Role::Host)
        {
            // An enemy or an item: the client drops its copy at once instead of waiting for the digests.
            if (LoadBE32(controller) != FODDER_VTABLE && LoadBE32(controller) != COLLECTABLE_VTABLE)
                return;
            uint64_t name = NameOf(actor);
            mp::drops::Gone(name);
            if (g_unloading)
                return;  // arriving late, it could take a level item of the new load with the same name
            // 12 bytes: the name, then this machine's clock (NowMs, as the records' header) when it was sent.
            uint8_t data[12];
            for (int i = 0; i < 8; ++i)
                data[i] = uint8_t(name >> (56 - i * 8));
            Put32(data + 8, uint32_t(mp::NowMs()));
            for (uint32_t k = 1; k < n.players; ++k)
                mp::net::SendEvent(k, EVENT_GONE, data, sizeof(data));
            return;
        }
        if (LoadBE32(controller) == FODDER_VTABLE)
        {
            // Client: an enemy this machine's game deleted. Its newer records are dropped (ClientApply), and unless
            // the host's GONE came for it just now, it died here: the next actor with its name waits (FollowHost).
            uint64_t name = NameOf(actor), now = mp::NowMs();
            n.forgetNext.push_back(name);
            auto gone = n.goneAt.find(name);
            if (gone == n.goneAt.end() || now - gone->second.at >= 2000)
                n.diedHere[name] = now;
        }
        if (n.removing || LoadBE32(controller) != COLLECTABLE_VTABLE)
            return;
        uint32_t player = PlayerActor(0);
        uint32_t mine = player ? LoadBE32(player + 44) : 0, its = LoadBE32(actor + 44);
        if (!GuestPointer(mine) || !GuestPointer(its))
            return;
        float dx = LoadF(mine + 48) - LoadF(its + 48), dy = LoadF(mine + 52) - LoadF(its + 52),
              dz = LoadF(mine + 56) - LoadF(its + 56);
        if (dx * dx + dy * dy + dz * dz > PICKUP_REACH * PICKUP_REACH)
            return;
        uint64_t name = NameOf(actor);
        if (mp::drops::NotMine(name))
            return;
        mp::drops::PickedUp(name);
        uint8_t data[8];
        for (int i = 0; i < 8; ++i)
            data[i] = uint8_t(name >> (56 - i * 8));
        SendEvent(0, EVENT_PICKUP, data, sizeof(data));
        if (mp::Trace())
            Log("[mp][pickup] took %016llX", (unsigned long long)name);
        (void)base;
    }

    bool RelayActive() { return N().useRelay; }
    uint32_t RelayRoom() { return N().relayRoom; }
}

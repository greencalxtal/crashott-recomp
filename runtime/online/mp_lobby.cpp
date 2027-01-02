// MULTIPLAYER sessions: the lobby protocol (mp_lobby.h).

#include "mp_lobby.h"
#include "mp.h"
#include "mp_addresses.h"
#include "mp_code.h"
#include "mp_colors.h"
#include "mp_nat.h"
#include "../diagnostics.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <utility>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace mp::lobby
{
    namespace
    {
        constexpr uint32_t VERSION = 22;  // 22: the host tells the cycling breakables' stage and frame (EVENT_PROPS); 21: the host tells the friendly fire rule (EVENT_RULES); 20: both 19s together (they were made apart); 19: a roster gives each player only its own token (the others are 0); 19: the host's mojo total carries the mojo room's score (EVENT_MOJO_TOTAL); 18: the host tells the moving pieces' clocks and places (EVENT_MOVERS); 17: the host tells the state of the dropped items (rest, blinking); 16: the host creates the dropped items;15: the level in the packets, the host's mojo total; 14: host clock and moves in the records, places in the pads, mounting; 2: the password goes hashed (PasswordHash); 3: cutscene skips in the roster; 4: positions in the pads;
                                         // 5: up to 8 players; 6: the players' colours (HELLO / PING: asked for, ROSTER: given);
                                         // 7: the players' skins (HELLO / PING / ROSTER); 8: cutscenes start together (PING: where a
                                         // client waits, ROSTER: the host's go);
                                         // 9: a client's hits go to the host (HIT packets, mp_net.cpp);
                                         // 10: hits carry the stage's strength, the host sends STAGE packets;
                                         // 11: spawned actors named the same everywhere, only characters' transforms mirrored; 13: the players' actions
        constexpr uint64_t RESEND_MS = 500, TIMEOUT_MS = 6000, DISCOVER_MS = 1000, SERVER_TTL_MS = 3500, JOIN_TIMEOUT_MS = 6000;
        constexpr uint64_t SKIP_KEEP_MS = 20000;  // a client still not at the cutscene the host skipped: forgotten after this
        constexpr uint64_t CODE_KEEP_MS = 2000;   // the host's invite code is built again this often (Discord and the menus ask every frame)
        // Waiting for the others at a cutscene (HoldAtCutscene): at most this long, at a level's start (the loads) and
        // in it; a member not heard for MEMBER_QUIET_MS is not waited for.
        constexpr uint64_t LOAD_WAIT_MS = 45000, CUTSCENE_WAIT_MS = 10000, MEMBER_QUIET_MS = 3000;
        constexpr size_t MAX_SERVERS = 16;     // the sessions the search lists
        constexpr int32_t MAX_START_LEVEL = 19;  // the story levels (mp_menu.cpp STORY_LEVELS = 20)

        enum Type : uint8_t { DISCOVER = 1, ANNOUNCE, HELLO, WELCOME, DENY, ROSTER, PING, PONG, LEAVE };

        struct Member
        {
            bool used = false;
            uint32_t token = 0;
            std::string name;
            uint32_t ip = 0;
            int port = 0;
            uint64_t seenAt = 0;
            uint32_t pingMs = 0;
            uint8_t wanted = 0, colour = colors::NONE;  // the colour the player asked for, and the one it has
            uint32_t skin = 0;  // its Crash skin (mp_skins.cpp)
            uint32_t waiting = 0;  // the cutscene it waits at (HoldAtCutscene), 0 = none
        };

        struct Session
        {
            State state = State::Off;
            Reason reason = Reason::None;
            // host
            uint32_t sessionId = 0;
            Member members[MAX_PLAYERS];  // by slot; slot 0 = the host
            std::string password;
            Options options;
            bool inGame = false;
            int32_t startLevel = -1;
            uint32_t seats = 0;  // the players the level was started with: its Crashes. A seat freed in it can be taken again
            uint32_t startId = 0;
            uint32_t skipId = 0, skipNode = 0;  // the cutscenes the host skipped (a counter) and the last one's node
            uint32_t go = 0;  // the last cutscene everybody was let into (HoldAtCutscene; host: given, client: the host's)
            uint64_t lastRoster = 0;
            // client
            uint32_t token = 0, hostIp = 0;  // hostIp 0: no answer yet; the address that answered (WELCOME, DENY) once there is one
            int hostPort = 0;
            struct Target
            {
                uint32_t ip;
                int port;
            };
            std::vector<Target> targets;  // what the code (or address) gave: HELLO goes to all of them until one answers
            bool wantSession = false;     // the code named the session: only its answers count
            uint16_t wantedSession = 0;
            std::string joinPassword, hostName;
            uint32_t slot = 0, rosterPlayers = 0;
            std::vector<Player> roster;
            uint64_t joinedAt = 0, lastHello = 0, lastPing = 0, heardAt = 0;
            uint32_t pingMs = 0, seenStartId = 0;
            bool firstRoster = true, inGameHost = false, hostLeftLevel = false;
            int32_t pendingStart = -1;
            uint32_t seenSkipId = 0, pendingSkipNode = 0;  // a skip of the host's not done here yet
            uint64_t pendingSkipAt = 0;
            // both: the cutscene this machine is held at (HoldAtCutscene), since when, and the one let go last
            uint32_t waitId = 0, releasedId = 0;
            uint64_t waitSince = 0;
            // searching
            struct Found
            {
                Server server;
                uint64_t seenAt;
                uint32_t sessionId;  // a host answers on the LAN and on 127.0.0.1: once in the list
            };
            std::vector<Found> servers;
            uint64_t lastDiscover = 0;
            uint32_t localIp = 0;  // host: its LAN address (the code)
        };

        std::mutex g_mutex;
        Session g_s;

        // ---- wire --------------------------------------------------------------------------------

        struct Writer
        {
            std::vector<uint8_t> b;
            explicit Writer(Type type, uint32_t session)
            {
                Put32(MAGIC);
                Put8(type);
                Put32(session);
            }
            void Put8(uint32_t v) { b.push_back(uint8_t(v)); }
            void Put16(uint32_t v) { Put8(v >> 8), Put8(v); }
            void Put32(uint32_t v) { Put16(v >> 16), Put16(v); }
            void PutStr(const std::string& s)
            {
                size_t n = std::min<size_t>(s.size(), 64);
                Put8(uint32_t(n));
                b.insert(b.end(), s.begin(), s.begin() + n);
            }
        };

        struct Reader
        {
            const uint8_t* p;
            const uint8_t* end;
            bool ok = true;
            uint32_t Get8()
            {
                if (p + 1 > end)
                    return ok = false, 0;
                return *p++;
            }
            uint32_t Get16() { uint32_t h = Get8(); return (h << 8) | Get8(); }
            uint32_t Get32() { uint32_t h = Get16(); return (h << 16) | Get16(); }
            std::string GetStr()
            {
                uint32_t n = Get8();
                if (p + n > end)
                    return ok = false, std::string();
                std::string s(reinterpret_cast<const char*>(p), n);
                p += n;
                return s;
            }
        };

        // Nothing goes to address 0 (a joiner before its host answers).
        void Send(uint32_t ip, int port, const Writer& w)
        {
            if (ip)
                net::SendTo(ip, port, w.b.data(), w.b.size());
        }

        // A-Z 0-9 and spaces, 12 letters.
        std::string CleanName(const std::string& raw)
        {
            std::string out;
            for (char c : raw)
                if (std::isalnum(uint8_t(c)) || c == ' ')
                    out += char(std::toupper(uint8_t(c)));
            if (out.size() > 12)
                out.resize(12);
            return out;
        }

        // A name as received (HELLO, ANNOUNCE, ROSTER): cleaned, CRASH when nothing is left.
        std::string ReceivedName(const std::string& raw)
        {
            std::string out = CleanName(raw);
            return out.empty() ? std::string("CRASH") : out;
        }

        uint32_t Random32()
        {
            static std::mt19937 rng{ std::random_device{}() ^ uint32_t(NowMs()) };
            uint32_t v;
            do
                v = rng();
            while (!v);
            return v;
        }

        uint32_t Count(const Session& s)
        {
            uint32_t n = 0;
            for (const Member& m : s.members)
                n += m.used;
            return n;
        }

        // This machine's LAN address: the source address a datagram to a private network would get
        // (a UDP connect sends nothing).
        uint32_t LocalIp()
        {
            uint32_t found = 0x7F000001;
            for (uint32_t probe : { 0x0A0A0A0Au, 0xC0A80001u, 0x08080808u })
            {
                int sock = int(socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
                if (sock < 0)
                    continue;
                sockaddr_in to{};
                to.sin_family = AF_INET;
                to.sin_addr.s_addr = htonl(probe);
                to.sin_port = htons(9);
                sockaddr_in local{};
                socklen_t size = sizeof(local);
                bool ok = connect(sock, reinterpret_cast<sockaddr*>(&to), sizeof(to)) == 0
                          && getsockname(sock, reinterpret_cast<sockaddr*>(&local), &size) == 0;
#ifdef _WIN32
                closesocket(sock);
#else
                close(sock);
#endif
                uint32_t ip = ntohl(local.sin_addr.s_addr);
                if (ok && ip && (ip >> 24) != 127)
                    return ip;
            }
            return found;
        }

        // The password as HELLO carries it: FNV-1a 64 in hex, not the text (UDP is readable on the way).
        std::string PasswordHash(const std::string& password)
        {
            uint64_t h = 0xCBF29CE484222325ull;
            for (char c : "crash-mp:" + password)
                h = (h ^ uint8_t(c)) * 0x100000001B3ull;
            char text[17];
            snprintf(text, sizeof(text), "%016llx", (unsigned long long)h);
            return text;
        }

        // The roster as the menu shows it (host side).
        std::vector<Player> HostRoster(const Session& s)
        {
            std::vector<Player> out;
            for (uint32_t slot = 0; slot < MAX_PLAYERS; ++slot)
                if (s.members[slot].used)
                    out.push_back({ slot, s.members[slot].name, s.members[slot].pingMs, slot == 0, s.members[slot].colour, s.members[slot].skin });
            return out;
        }

        // Slots stay 0..n-1 in join order while no level runs (the players' order in the game).
        void Compact(Session& s)
        {
            if (s.inGame)
                return;
            Member packed[MAX_PLAYERS];
            uint32_t next = 0;
            for (const Member& m : s.members)
                if (m.used)
                    packed[next++] = m;
            for (uint32_t i = 0; i < MAX_PLAYERS; ++i)
                s.members[i] = packed[i];
        }

        // The game's view of the session: player count and, on the host, the clients' addresses.
        void ApplyHost(Session& s)
        {
            uint32_t count = Count(s);
            if (!s.inGame)
            {
                mp::SetSession(true, count);
                net::SetRole(net::Role::Host, 0, count, 0, 0);
            }
            for (uint32_t slot = 1; slot < MAX_PLAYERS; ++slot)
                if (s.members[slot].used)
                    net::SetClientAddress(slot, s.members[slot].ip, s.members[slot].port);
        }

        // Host: every player's colour (mp_colors.h). A player who has the colour it asked for keeps it;
        // the others, in slot order, get theirs if nobody has it, else the next free one after it. The
        // host's own is its setting. True when one changed.
        bool ResolveColours(Session& s)
        {
            s.members[0].wanted = uint8_t(colors::Mine());
            uint32_t taken = 0;
            bool keep[MAX_PLAYERS] = {}, changed = false;
            for (uint32_t slot = 0; slot < MAX_PLAYERS; ++slot)
            {
                const Member& m = s.members[slot];
                if (m.used && m.colour == m.wanted && m.colour < colors::Count() && !(taken & (1u << m.colour)))
                    keep[slot] = true, taken |= 1u << m.colour;
            }
            for (uint32_t slot = 0; slot < MAX_PLAYERS; ++slot)
            {
                Member& m = s.members[slot];
                if (!m.used || keep[slot])
                    continue;
                uint8_t colour = uint8_t(colors::NextFree(m.wanted < colors::Count() ? m.wanted : 0, 1, taken));
                if (colour != m.colour)
                {
                    changed = true;
                    Log("[lobby] %s: colour %s%s", m.name.c_str(), colors::Get(colour).id, colour != m.wanted ? " (the one asked for is taken)" : "");
                }
                m.colour = colour;
                taken |= 1u << colour;
            }
            uint8_t colours[MAX_PLAYERS];
            for (uint32_t slot = 0; slot < MAX_PLAYERS; ++slot)
                colours[slot] = s.members[slot].used ? s.members[slot].colour : colors::NONE;
            colors::SetSlotColours(colours, MAX_PLAYERS);
            uint32_t skins[MAX_PLAYERS];
            for (uint32_t slot = 0; slot < MAX_PLAYERS; ++slot)
                skins[slot] = s.members[slot].used ? s.members[slot].skin : 0;
            mp::skins::SetSlotSkins(skins, MAX_PLAYERS);
            return changed;
        }

        // Client: alive, its ping, colour, skin and the cutscene it waits at.
        void SendPing(Session& s, uint64_t now)
        {
            s.lastPing = now;
            Writer w(PING, s.sessionId);
            w.Put32(s.token);
            w.Put32(uint32_t(now));
            w.Put32(s.pingMs);
            w.Put8(colors::Mine());
            w.Put32(mp::skins::Local());
            w.Put32(s.waitId);
            Send(s.hostIp, s.hostPort, w);
        }

        // The roster for one recipient: its own token only, the others' are 0.
        Writer RosterFor(const Session& s, uint32_t recipient)
        {
            Writer w(ROSTER, s.sessionId);
            w.Put32(s.startId);
            w.Put32(uint32_t(s.startLevel));
            w.Put8(s.inGame);
            w.Put8(s.options.maxPlayers);
            w.Put8(s.options.knockOutSeconds);
            w.Put8(!s.password.empty());
            w.Put8(s.inGame ? s.seats : Count(s));
            w.Put8(Count(s));
            for (uint32_t slot = 0; slot < MAX_PLAYERS; ++slot)
            {
                const Member& m = s.members[slot];
                if (!m.used)
                    continue;
                w.Put8(slot);
                w.Put32(slot == recipient ? m.token : 0);
                w.PutStr(m.name);
                w.Put16(std::min<uint32_t>(m.pingMs, 65535));
                w.Put8(m.colour);
                w.Put32(m.skin);
            }
            w.Put32(s.skipId);
            w.Put32(s.skipNode);
            w.Put32(s.go);
            return w;
        }

        void SendRoster(Session& s)
        {
            ResolveColours(s);
            for (uint32_t slot = 1; slot < MAX_PLAYERS; ++slot)
                if (s.members[slot].used)
                    Send(s.members[slot].ip, s.members[slot].port, RosterFor(s, slot));
            s.lastRoster = NowMs();
        }

        void Deny(const Session& s, uint32_t ip, int port, uint32_t token, Reason reason)
        {
            Writer w(DENY, s.sessionId);
            w.Put32(token);
            w.Put8(uint8_t(reason));
            Send(ip, port, w);
        }

        void Fail(Session& s, Reason reason)
        {
            if (s.state == State::Joined || s.state == State::Joining)
            {
                // A client alone again: the game as it was (the level goes on without the mirror).
                mp::SetSession(false, 1);
                net::SetRole(net::Role::None, 0, 1, 0, 0);
            }
            s.state = State::Failed;
            s.reason = reason;
            colors::ClearSlotColours();
            mp::skins::ClearSlotSkins();
            Log("[lobby] %s", ReasonText(reason, settings::UiLanguage::English));
        }

        // ---- host --------------------------------------------------------------------------------

        void HostPacket(Session& s, Type type, Reader& r, uint32_t ip, int port)
        {
            uint64_t now = NowMs();
            if (type == DISCOVER)
            {
                Writer w(ANNOUNCE, s.sessionId);
                w.Put32(VERSION);
                w.PutStr(s.members[0].name);
                w.Put8(Count(s));
                w.Put8(s.options.maxPlayers);
                w.Put8(!s.password.empty());
                w.Put8(s.inGame);
                Send(ip, port, w);
                return;
            }
            if (type == HELLO)
            {
                uint32_t version = r.Get32(), token = r.Get32();
                std::string name = ReceivedName(r.GetStr()), password = r.GetStr();
                if (!r.ok || !token)
                    return;
                uint8_t wanted = uint8_t(r.Get8());  // (an older version has none: refused below)
                uint32_t skin = r.Get32();
                for (uint32_t slot = 1; slot < MAX_PLAYERS; ++slot)
                    if (s.members[slot].used && s.members[slot].token == token)
                    {
                        // The address stays: a new client sends HELLO to several of the host's addresses (PING sets it).
                        s.members[slot].seenAt = now;
                        Writer w(WELCOME, s.sessionId);
                        w.Put32(token);
                        w.Put8(slot);
                        Send(ip, port, w);
                        return;  // a repeated HELLO
                    }
                uint32_t slot = 1;
                while (slot < MAX_PLAYERS && s.members[slot].used)
                    ++slot;
                // In a level: only the seat of a player who left it (its Crash is there, RestorePlayer).
                Reason refuse = version != VERSION ? Reason::Version
                                : s.inGame && slot >= s.seats ? Reason::Started
                                : !s.password.empty() && password != PasswordHash(s.password) ? Reason::Password
                                : Count(s) >= s.options.maxPlayers ? Reason::Full
                                : Reason::None;
                if (refuse != Reason::None)
                {
                    Log("[lobby] %s refused: %s", name.c_str(), ReasonText(refuse, settings::UiLanguage::English));
                    Deny(s, ip, port, token, refuse);
                    return;
                }
                if (slot >= MAX_PLAYERS)
                    return;
                s.members[slot] = { true, token, name, ip, port, now, 0, wanted };
                s.members[slot].skin = skin;
                Log("[lobby] %s joined as player %u", s.members[slot].name.c_str(), slot + 1);
                Writer w(WELCOME, s.sessionId);
                w.Put32(token);
                w.Put8(slot);
                Send(ip, port, w);
                ApplyHost(s);
                SendRoster(s);
                return;
            }
            uint32_t token = r.Get32();
            if (!r.ok)
                return;
            uint32_t slot = 1;
            while (slot < MAX_PLAYERS && !(s.members[slot].used && s.members[slot].token == token))
                ++slot;
            if (slot >= MAX_PLAYERS)
                return;
            Member& m = s.members[slot];
            m.seenAt = now;
            if (type == PING)
            {
                uint32_t sent = r.Get32(), rtt = r.Get32();
                uint8_t wanted = uint8_t(r.Get8());
                uint32_t skin = r.Get32(), waiting = r.Get32();
                if (r.ok)
                {
                    // The address the player's pings come from is the one it is reached at (the game's too).
                    if (ip != m.ip || port != m.port)
                    {
                        m.ip = ip, m.port = port;
                        net::SetClientAddress(slot, ip, port);
                    }
                    m.pingMs = rtt;
                    if (waiting != m.waiting && waiting)
                        Log("[lobby] %s waits at the cutscene %u", m.name.c_str(), waiting);
                    m.waiting = waiting;
                }
                Writer w(PONG, s.sessionId);
                w.Put32(token);
                w.Put32(sent);
                Send(ip, port, w);
                if (r.ok && wanted != m.wanted)
                {
                    m.wanted = wanted;  // the player picked another colour in its lobby
                    if (ResolveColours(s))
                        SendRoster(s);
                }
                if (r.ok && skin != m.skin)
                {
                    m.skin = skin;  // the player wore another skin (its HUB, or SKIN AND COLOR)
                    Log("[lobby] %s: skin %08X", m.name.c_str(), skin);
                    SendRoster(s);
                }
            }
            else if (type == LEAVE)
            {
                Log("[lobby] %s left", m.name.c_str());
                m = {};
                Compact(s);
                ApplyHost(s);
                SendRoster(s);
            }
        }

        void HostTick(Session& s)
        {
            uint64_t now = NowMs();
            bool changed = false;
            for (uint32_t slot = 1; slot < MAX_PLAYERS; ++slot)
            {
                Member& m = s.members[slot];
                if (m.used && now - m.seenAt > TIMEOUT_MS)
                {
                    Log("[lobby] %s timed out", m.name.c_str());
                    m = {};
                    changed = true;
                }
            }
            if (changed)
            {
                Compact(s);
                ApplyHost(s);
            }
            if (ResolveColours(s))
                changed = true;  // the host picked another colour
            if (uint32_t skin = mp::skins::Local(); skin != s.members[0].skin)
            {
                s.members[0].skin = skin;  // the host wore another skin
                changed = true;
            }
            if (changed || now - s.lastRoster >= RESEND_MS)
                SendRoster(s);
        }

        // ---- client ------------------------------------------------------------------------------

        void ClientPacket(Session& s, Type type, uint32_t session, Reader& r, uint32_t ip, int port)
        {
            uint64_t now = NowMs();
            if (type == ANNOUNCE && s.state == State::Searching)
            {
                Server server;
                uint32_t version = r.Get32();
                server.ip = ip, server.port = port;
                server.name = ReceivedName(r.GetStr());
                server.players = r.Get8(), server.maxPlayers = r.Get8();
                server.locked = r.Get8(), server.inGame = r.Get8();
                if (!r.ok || version != VERSION)
                    return;
                for (auto& found : s.servers)
                    if (found.sessionId == session)
                    {
                        // The LAN address is the one other machines can use too.
                        if ((ip >> 24) == 127 && (found.server.ip >> 24) != 127)
                            server.ip = found.server.ip, server.port = found.server.port;
                        found.server = server, found.seenAt = now;
                        return;
                    }
                if (s.servers.size() >= MAX_SERVERS)
                    return;
                s.servers.push_back({ server, now, session });
                Log("[lobby] found %s (%u/%u%s)", server.name.c_str(), server.players, server.maxPlayers,
                    server.locked ? ", password" : "");
                return;
            }
            if (s.state != State::Joining && s.state != State::Joined)
                return;
            if (s.hostIp == 0)
            {
                // Not fixed yet: the first WELCOME or DENY with our token (and the code's session) is the host's, from
                // whatever address it came (it may not be one asked for, a NAT or a second interface).
                Reader peek = r;
                uint32_t token = peek.Get32();
                if ((type != WELCOME && type != DENY) || !peek.ok || token != s.token)
                    return;
                if (s.wantSession && (session & 0xFFFF) != s.wantedSession)
                    return;
                s.hostIp = ip, s.hostPort = port;
            }
            else if (ip != s.hostIp || port != s.hostPort)
                return;
            s.heardAt = now;
            if (type == WELCOME)
            {
                uint32_t token = r.Get32(), slot = r.Get8();
                if (!r.ok || token != s.token || s.state == State::Joined || slot < 1 || slot >= MAX_PLAYERS)
                    return;
                s.state = State::Joined;
                s.slot = slot;
                s.sessionId = session;
                Log("[lobby] joined as player %u", slot + 1);
            }
            else if (type == DENY)
            {
                uint32_t token = r.Get32(), code = r.Get8();
                // The reasons a host refuses with (Full to Version, the enum's order); others are ignored.
                if (r.ok && token == s.token && code >= uint32_t(Reason::Full) && code <= uint32_t(Reason::Version))
                    Fail(s, Reason(code));
            }
            else if (type == PONG)
            {
                uint32_t token = r.Get32(), sent = r.Get32();
                if (r.ok && token == s.token)
                    s.pingMs = uint32_t(now) - sent;
            }
            else if (type == ROSTER && s.state == State::Joined)
            {
                uint32_t startId = r.Get32();
                int32_t level = int32_t(r.Get32());
                bool inGame = r.Get8();
                uint32_t maxPlayers = r.Get8(), knockOut = r.Get8();
                bool locked = r.Get8();
                (void)locked;
                uint32_t seats = r.Get8(), count = r.Get8();
                // Out of range anywhere: the whole packet is ignored (nothing below has run yet).
                bool valid = count <= MAX_PLAYERS && maxPlayers >= 2 && maxPlayers <= MAX_PLAYERS && seats >= 1
                             && seats <= MAX_PLAYERS && level >= -1 && level <= MAX_START_LEVEL;
                std::vector<Player> roster;
                uint32_t mySlot = s.slot;
                for (uint32_t i = 0; i < count && r.ok; ++i)
                {
                    Player p;
                    p.slot = r.Get8();
                    uint32_t token = r.Get32();
                    p.name = ReceivedName(r.GetStr());
                    p.pingMs = r.Get16();
                    p.colour = uint8_t(r.Get8());
                    p.skin = r.Get32();
                    p.me = token == s.token;
                    if (p.slot >= MAX_PLAYERS)
                        valid = false;
                    if (p.me)
                        mySlot = p.slot;
                    roster.push_back(p);
                }
                uint32_t skipId = r.Get32(), skipNode = r.Get32(), go = r.Get32();
                if (!r.ok || !valid)
                    return;
                s.options.maxPlayers = uint8_t(maxPlayers);
                s.options.knockOutSeconds = uint8_t(knockOut);
                for (const Player& p : roster)
                    if (p.slot == 0)
                        s.hostName = p.name;
                s.go = go;
                s.roster = roster;
                {
                    uint8_t colours[MAX_PLAYERS];
                    std::fill(std::begin(colours), std::end(colours), colors::NONE);
                    for (const Player& p : roster)
                        if (p.slot < MAX_PLAYERS)
                            colours[p.slot] = p.colour;
                    colors::SetSlotColours(colours, MAX_PLAYERS);
                    uint32_t skins[MAX_PLAYERS] = {};
                    for (const Player& p : roster)
                        if (p.slot < MAX_PLAYERS)
                            skins[p.slot] = p.skin;
                    mp::skins::SetSlotSkins(skins, MAX_PLAYERS);
                }
                // A cutscene the host skipped: this machine skips it when it plays it (or already does).
                if (skipId != s.seenSkipId)
                {
                    if (s.seenSkipId || !s.firstRoster)
                    {
                        s.pendingSkipNode = skipNode, s.pendingSkipAt = now;
                        Log("[lobby] the host skipped the cutscene of node %u", skipNode);
                    }
                    s.seenSkipId = skipId;
                }
                if (s.inGameHost && !inGame)
                {
                    s.hostLeftLevel = true;
                    Log("[lobby] the host left the level");
                }
                s.inGameHost = inGame;
                // Slot and player count follow the host's while it is in the menus (fixed in a level).
                if (!inGame && (mySlot != s.slot || count != s.rosterPlayers || s.firstRoster))
                {
                    s.slot = mySlot, s.rosterPlayers = count, s.firstRoster = false;
                    mp::SetSession(true, count);
                    net::SetRole(net::Role::Client, s.slot, count, s.hostIp, s.hostPort);
                }
                if (startId != s.seenStartId)
                {
                    s.seenStartId = startId;
                    if (inGame && level >= 0)  // (also a level already going on: this player came back to it)
                    {
                        s.slot = mySlot, s.rosterPlayers = seats, s.firstRoster = false;
                        mp::SetSession(true, seats);
                        net::SetRole(net::Role::Client, s.slot, seats, s.hostIp, s.hostPort);
                        s.pendingStart = level;
                        Log("[lobby] the host started level %d: following (player %u of %u)", level, s.slot + 1, seats);
                    }
                }
            }
        }

        void ClientTick(Session& s)
        {
            uint64_t now = NowMs();
            if (s.state == State::Searching)
            {
                if (now - s.lastDiscover >= DISCOVER_MS)
                {
                    s.lastDiscover = now;
                    Writer w(DISCOVER, 0);
                    w.Put32(VERSION);
                    int port = DEFAULT_PORT;
                    if (const char* p = getenv("CRASH_MP_PORT"))
                        port = atoi(p);
                    net::Broadcast(port, w.b.data(), w.b.size());
                    net::SendTo(0x7F000001, port, w.b.data(), w.b.size());
                }
                s.servers.erase(std::remove_if(s.servers.begin(), s.servers.end(),
                                               [&](const auto& e) { return now - e.seenAt > SERVER_TTL_MS; }),
                                s.servers.end());
                return;
            }
            if (s.state == State::Joining)
            {
                if (now - s.joinedAt > JOIN_TIMEOUT_MS)
                {
                    Fail(s, Reason::NoAnswer);
                    return;
                }
                if (now - s.lastHello >= RESEND_MS)
                {
                    s.lastHello = now;
                    Writer w(HELLO, 0);
                    w.Put32(VERSION);
                    w.Put32(s.token);
                    w.PutStr(LocalName());
                    w.PutStr(s.joinPassword.empty() ? std::string() : PasswordHash(s.joinPassword));
                    w.Put8(colors::Mine());
                    w.Put32(mp::skins::Local());
                    if (s.hostIp)
                        Send(s.hostIp, s.hostPort, w);
                    else
                        for (const Session::Target& t : s.targets)
                            Send(t.ip, t.port, w);
                }
                return;
            }
            if (s.state == State::Joined)
            {
                if (now - s.heardAt > TIMEOUT_MS)
                {
                    Fail(s, Reason::HostLeft);
                    return;
                }
                if (now - s.lastPing >= RESEND_MS)
                    SendPing(s, now);
            }
        }
    }

    // ---- menu side -------------------------------------------------------------------------------

    namespace
    {
        // CRASH_MP_NAME, else the OS user's (the device's model on Android).
        std::string DefaultName()
        {
            static std::string name = [] {
                std::string raw;
                if (const char* env = getenv("CRASH_MP_NAME"))
                    raw = env;
#ifdef _WIN32
                if (raw.empty())
                {
                    char user[64] = {};
                    DWORD size = sizeof(user);
                    if (GetUserNameA(user, &size))
                        raw = user;
                }
#elif defined(__ANDROID__)
                if (raw.empty())
                {
                    char model[PROP_VALUE_MAX] = {};  // no user name on Android: the device's model (SM-X920)
                    if (__system_property_get("ro.product.model", model) > 0)
                        raw = model;
                }
#else
                if (raw.empty() && getenv("USER"))
                    raw = getenv("USER");
#endif
                std::string out = CleanName(raw);
                return out.empty() ? std::string("CRASH") : out;
            }();
            return name;
        }

        std::mutex g_nameMutex;
        std::string g_localName;  // SetLocalName's (the MULTIPLAYER screens: the saved one)
    }

    std::string LocalName()
    {
        std::lock_guard<std::mutex> lock(g_nameMutex);
        return g_localName.empty() ? DefaultName() : g_localName;
    }

    void SetLocalName(const std::string& name)
    {
        std::string clean = CleanName(name);
        std::lock_guard<std::mutex> lock(g_nameMutex);
        if (clean != g_localName)
            Log("[lobby] player name: %s", clean.empty() ? "(default)" : clean.c_str());
        g_localName = clean;
    }


    bool Host()
    {
        Leave();
        int port = DEFAULT_PORT;
        if (const char* p = getenv("CRASH_MP_PORT"))
            port = atoi(p);
        std::lock_guard<std::mutex> lock(g_mutex);
        g_s = {};
        if (!net::Open(port))
        {
            Fail(g_s, Reason::PortTaken);
            return false;
        }
        g_s.state = State::Hosting;
        g_s.sessionId = Random32();
        g_s.members[0] = { true, 0, LocalName(), 0, 0, NowMs(), 0, uint8_t(colors::Mine()) };
        g_s.members[0].skin = mp::skins::Local();
        g_s.localIp = LocalIp();
        if (const char* password = getenv("CRASH_MP_PASSWORD"))  // tests
            for (const char* c = password; *c; c++)
                g_s.password += char(std::toupper(uint8_t(*c)));
        ApplyHost(g_s);
        nat::Open(net::LocalPort(), g_s.localIp);  // the internet code, once the router and STUN answer
        Log("[lobby] hosting on port %d", net::LocalPort());
        return true;
    }

    void Search()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_s.state == State::Searching)
            return;
        if (g_s.state != State::Off && g_s.state != State::Failed)
            return;
        g_s = {};
        if (!net::IsOpen() && !net::Open(0))
        {
            Fail(g_s, Reason::PortTaken);
            return;
        }
        g_s.state = State::Searching;
        Log("[lobby] searching the LAN");
    }

    std::vector<Server> Servers()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        std::vector<Server> out;
        for (const auto& e : g_s.servers)
            out.push_back(e.server);
        return out;
    }

    bool Join(const std::string& codeOrAddress, const std::string& password)
    {
        // The text is never logged: it is an address or a code, which is the host's.
        mp::code::Parsed parsed = mp::code::Parse(codeOrAddress);
        if (parsed.kind != mp::code::Kind::Code && parsed.kind != mp::code::Kind::Address)
        {
            switch (parsed.kind)
            {
            case mp::code::Kind::NoDots: Log("[lobby] an address needs its dots, like 192.168.0.10"); break;
            case mp::code::Kind::Newer: Log("[lobby] that invite code is from a newer version"); break;
            default: Log("[lobby] not an invite code nor an address"); break;
            }
            std::lock_guard<std::mutex> lock(g_mutex);
            Fail(g_s, parsed.kind == mp::code::Kind::Newer ? Reason::Version : Reason::NoAnswer);
            return false;
        }
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_s.state == State::Hosting)
            return false;
        auto servers = g_s.servers;
        g_s = {};
        g_s.servers = servers;
        if (!net::IsOpen() && !net::Open(0))
        {
            Fail(g_s, Reason::PortTaken);
            return false;
        }
        g_s.state = State::Joining;
        g_s.token = Random32();
        for (uint32_t ip : parsed.invite.addresses)
        {
            g_s.targets.push_back({ ip, int(parsed.invite.port) });
            // A router may forward another port than the game's: then the code carries that one, and the
            // host's own networks still answer on the usual port.
            if (parsed.kind == mp::code::Kind::Code && parsed.invite.port != DEFAULT_PORT)
                g_s.targets.push_back({ ip, DEFAULT_PORT });
        }
        g_s.wantSession = parsed.hasSession;
        g_s.wantedSession = parsed.invite.session;
        g_s.joinPassword = password;
        g_s.joinedAt = NowMs();
        Log("[lobby] joining (%zu address%s)", g_s.targets.size(), g_s.targets.size() == 1 ? "" : "es");
        return true;
    }

    void Leave()
    {
        bool close = false;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (g_s.state == State::Joined || g_s.state == State::Joining)
            {
                Writer w(LEAVE, g_s.sessionId);
                w.Put32(g_s.token);
                Send(g_s.hostIp, g_s.hostPort, w);
            }
            if (g_s.state == State::Hosting)
                nat::Close();
            if (g_s.state == State::Hosting)
                for (uint32_t slot = 1; slot < MAX_PLAYERS; ++slot)
                    if (g_s.members[slot].used)
                        Deny(g_s, g_s.members[slot].ip, g_s.members[slot].port, g_s.members[slot].token, Reason::HostLeft);
            close = g_s.state != State::Off;
            g_s = {};
            colors::ClearSlotColours();
            mp::skins::ClearSlotSkins();
        }
        if (close)
        {
            mp::SetSession(false, 1);
            net::SetRole(net::Role::None, 0, 1, 0, 0);
            net::Close();
            Log("[lobby] session closed");
        }
    }

    State GetState()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        return g_s.state;
    }

    Reason LastReason()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        return g_s.reason;
    }

    const char* ReasonText(Reason reason, settings::UiLanguage language)
    {
        using settings::Tr;
        switch (reason)
        {
        case Reason::Full: return Tr({ "THE GAME IS FULL", "A PARTIDA ESTA CHEIA", "LA PARTIE EST COMPLÈTE", "DAS SPIEL IST VOLL", "LA PARTIDA ESTÁ LLENA", "LA PARTITA È PIENA", "HET SPEL IS VOL" }, language);
        case Reason::Password: return Tr({ "WRONG PASSWORD", "SENHA ERRADA", "MOT DE PASSE INCORRECT", "FALSCHES PASSWORT", "CLAVE INCORRECTA", "PASSWORD ERRATA", "FOUT WACHTWOORD" }, language);
        case Reason::Kicked: return Tr({ "YOU WERE KICKED", "VOCE FOI EXPULSO", "VOUS AVEZ ÉTÉ EXPULSÉ", "DU WURDEST RAUSGEWORFEN", "TE HAN EXPULSADO", "SEI STATO ESPULSO", "JE BENT UITGESCHOPT" }, language);
        case Reason::Started: return Tr({ "THE GAME HAS STARTED", "A PARTIDA JA COMECOU", "LA PARTIE A DÉJÀ COMMENCÉ", "DAS SPIEL HAT BEGONNEN", "LA PARTIDA YA HA EMPEZADO", "LA PARTITA È GIÀ INIZIATA", "HET SPEL IS AL BEGONNEN" }, language);
        case Reason::Version: return Tr({ "DIFFERENT VERSION", "VERSAO DIFERENTE", "VERSION DIFFÉRENTE", "ANDERE VERSION", "VERSIÓN DISTINTA", "VERSIONE DIVERSA", "ANDERE VERSIE" }, language);
        case Reason::NoAnswer: return Tr({ "NO ANSWER FROM THE HOST", "SEM RESPOSTA DO HOST", "PAS DE RÉPONSE DE L'HÔTE", "KEINE ANTWORT VOM HOST", "SIN RESPUESTA DEL HOST", "NESSUNA RISPOSTA DELL'HOST", "GEEN ANTWOORD VAN DE HOST" }, language);
        case Reason::HostLeft: return Tr({ "THE HOST LEFT", "O HOST SAIU", "L'HÔTE A QUITTÉ", "DER HOST HAT VERLASSEN", "EL HOST SE FUE", "L'HOST SE N'È ANDATO", "DE HOST IS WEG" }, language);
        case Reason::PortTaken: return Tr({ "PORT IN USE", "PORTA EM USO", "PORT DÉJÀ UTILISÉ", "PORT BELEGT", "PUERTO EN USO", "PORTA IN USO", "POORT IN GEBRUIK" }, language);
        default: return "";
        }
    }

    std::vector<Player> Players()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_s.state == State::Hosting)
            return HostRoster(g_s);
        return g_s.roster;
    }

    namespace
    {
        // The host's code, from its public address (when there is one) and its LAN addresses. Menus and Discord ask
        // every frame, so it is built again only when the session, the port or the public address changed, or after
        // CODE_KEEP_MS (System() lists the interfaces).
        struct CodeCache
        {
            std::string code;
            uint64_t at = 0;
            uint16_t session = 0;
            uint16_t port = 0;
            uint32_t publicIp = 0;
            int publicPort = 0;
        };
        CodeCache g_code;  // g_mutex

        std::string HostCode(const Session& s)
        {
            uint32_t publicIp = 0;
            int publicPort = 0;
            if (!nat::PublicAddress(publicIp, publicPort))
            {
                publicIp = 0;
                publicPort = net::LocalPort();
            }
            uint64_t now = NowMs();
            uint16_t session = uint16_t(s.sessionId), port = uint16_t(publicPort);
            if (!g_code.code.empty() && now - g_code.at < CODE_KEEP_MS && g_code.session == session && g_code.port == port
                && g_code.publicIp == publicIp)
                return g_code.code;
            mp::code::Invite invite;
            invite.session = session;
            invite.port = port;
            invite.addresses = mp::addresses::Select(mp::addresses::System(), publicIp);
            if (invite.addresses.empty())
                invite.addresses.push_back(s.localIp);
            g_code = { mp::code::Encode(invite), now, session, port, publicIp, publicPort };
            return g_code.code;
        }
    }

    std::string InviteCode()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_s.state == State::Hosting)
            return HostCode(g_s);
        // A joiner: the address that answered, with the session it joined.
        if (g_s.state == State::Joined || (g_s.state == State::Joining && g_s.hostIp && g_s.wantSession))
        {
            mp::code::Invite invite;
            invite.session = g_s.state == State::Joined ? uint16_t(g_s.sessionId) : g_s.wantedSession;
            invite.port = uint16_t(g_s.hostPort);
            invite.addresses = { g_s.hostIp };
            return mp::code::Encode(invite);
        }
        return {};
    }

    const char* InternetText(settings::UiLanguage language)
    {
        using settings::Tr;
        switch (nat::GetState())
        {
        case nat::State::Working: return Tr({ "Internet: checking...", "Internet: verificando...", "Internet : vérification...", "Internet: wird geprüft...", "Internet: comprobando...", "Internet: verifica in corso...", "Internet: controleren..." }, language);
        case nat::State::Open: return Tr({ "Internet: open", "Internet: aberta", "Internet : ouvert", "Internet: offen", "Internet: abierta", "Internet: aperta", "Internet: open" }, language);
        case nat::State::Unknown: return Tr({ "Internet: forward UDP port 47810 on the router", "Internet: abra a porta UDP 47810 no roteador", "Internet : ouvrez le port UDP 47810 sur le routeur", "Internet: UDP-Port 47810 am Router freigeben", "Internet: abre el puerto UDP 47810 en el router", "Internet: apri la porta UDP 47810 sul router", "Internet: zet UDP-poort 47810 open op de router" }, language);
        case nat::State::Closed: return Tr({ "Internet: your network does not allow it (use a VPN)", "Internet: sua rede não permite (use uma VPN)", "Internet : votre réseau ne le permet pas (utilisez un VPN)", "Internet: Ihr Netzwerk erlaubt es nicht (nutzen Sie ein VPN)", "Internet: tu red no lo permite (usa una VPN)", "Internet: la tua rete non lo consente (usa una VPN)", "Internet: je netwerk staat dit niet toe (gebruik een VPN)" }, language);
        default: return "";
        }
    }

    void Kick(uint32_t slot)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_s.state != State::Hosting || slot == 0 || slot >= MAX_PLAYERS || !g_s.members[slot].used)
            return;
        Member& m = g_s.members[slot];
        Log("[lobby] %s kicked", m.name.c_str());
        Deny(g_s, m.ip, m.port, m.token, Reason::Kicked);
        m = {};
        Compact(g_s);
        ApplyHost(g_s);
        SendRoster(g_s);
    }

    void SetPassword(const std::string& password)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_s.password = password;
        Log("[lobby] password %s", password.empty() ? "removed" : "set");
    }

    std::string Password()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        return g_s.password;
    }

    Options GetOptions()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        return g_s.options;
    }

    void SetOptions(const Options& options)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_s.state != State::Hosting)
            return;
        g_s.options = options;
        g_s.options.maxPlayers = std::clamp<uint32_t>(options.maxPlayers, std::max<uint32_t>(2, Count(g_s)), MAX_PLAYERS);
        Log("[lobby] options: %u players, knock-out %u s", g_s.options.maxPlayers, g_s.options.knockOutSeconds);
        SendRoster(g_s);
    }

    bool HostInGame()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        return g_s.state == State::Hosting ? g_s.inGame : g_s.inGameHost;
    }

    void HostLevelStarted(int32_t levelIndex)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_s.state != State::Hosting)
            return;
        if (g_s.inGame)
        {
            g_s.startLevel = levelIndex;  // the next level: where a player who comes back goes
            return;
        }
        Compact(g_s);
        ApplyHost(g_s);
        g_s.inGame = true;
        g_s.seats = Count(g_s);
        g_s.startLevel = levelIndex;
        g_s.startId++;
        g_s.go = 0;
        Log("[lobby] level %d started with %u player(s)", levelIndex, Count(g_s));
        SendRoster(g_s);
    }

    void HostBackInMenus()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_s.state != State::Hosting || !g_s.inGame)
            return;
        g_s.inGame = false;
        Log("[lobby] back in the menus: players can join again");
        SendRoster(g_s);
    }

    bool TakeStart(int32_t& levelIndex)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_s.pendingStart < 0)
            return false;
        levelIndex = g_s.pendingStart;
        g_s.pendingStart = -1;
        return true;
    }

    void HostSkippedCutscene(uint32_t node)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_s.state != State::Hosting)
            return;
        g_s.skipId++;
        g_s.skipNode = node;
        SendRoster(g_s);
    }

    bool TakeCutsceneSkip(uint32_t node)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_s.pendingSkipNode || NowMs() - g_s.pendingSkipAt > SKIP_KEEP_MS)
            return g_s.pendingSkipNode = 0, false;
        if (g_s.pendingSkipNode != node)
            return false;
        g_s.pendingSkipNode = 0;
        return true;
    }

    bool HoldAtCutscene(uint32_t id, bool load)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        Session& s = g_s;
        bool host = s.state == State::Hosting;
        if ((!host && s.state != State::Joined) || (host && Count(s) < 2) || id == s.releasedId)
            return false;
        uint64_t now = NowMs();
        if (id != s.waitId)
        {
            s.waitId = id, s.waitSince = now;
            Log("[lobby] cutscene %u: waiting for the others", id);
            if (!host)
                SendPing(s, now);
        }
        bool ready = true;
        if (host)
        {
            for (uint32_t slot = 1; slot < MAX_PLAYERS; ++slot)
            {
                const Member& m = s.members[slot];
                if (m.used && now - m.seenAt < MEMBER_QUIET_MS && m.waiting != id)
                    ready = false;
            }
        }
        else
            ready = s.go == id;
        bool late = now - s.waitSince >= (load ? LOAD_WAIT_MS : CUTSCENE_WAIT_MS);
        if (!ready && !late)
            return true;
        Log("[lobby] cutscene %u: %s after %.1f s", id, ready ? "everybody there" : "not everybody came, going on",
            (now - s.waitSince) / 1000.0);
        s.releasedId = id, s.waitId = 0;
        if (host)
        {
            s.go = id;
            SendRoster(s);
        }
        else
            SendPing(s, now);
        return false;
    }

    void CutsceneHoldDone()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_s.releasedId = 0;
        g_s.waitId = 0;
    }

    bool IsClient()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        return g_s.state == State::Joined;
    }

    bool TakeHostLeftLevel()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        return std::exchange(g_s.hostLeftLevel, false);
    }

    uint32_t KnockOutSeconds()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        return g_s.state == State::Hosting || g_s.state == State::Joined ? g_s.options.knockOutSeconds : 0;
    }

    std::string FormatAddress(uint32_t ip, int port)
    {
        char text[32];
        snprintf(text, sizeof(text), "%u.%u.%u.%u:%d", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255, port);
        return text;
    }

    // ---- I/O thread ------------------------------------------------------------------------------

    void OnPacket(uint32_t ip, int port, const uint8_t* data, size_t size)
    {
        Reader r{ data + 4, data + size };
        Type type = Type(r.Get8());
        uint32_t session = r.Get32();
        if (!r.ok)
            return;
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_s.state == State::Hosting)
        {
            if (type == DISCOVER || type == HELLO || session == g_s.sessionId)
                HostPacket(g_s, type, r, ip, port);
        }
        else
            ClientPacket(g_s, type, session, r, ip, port);
    }

    void IoTick()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_s.state == State::Hosting)
            HostTick(g_s);
        else if (g_s.state != State::Off && g_s.state != State::Failed)
            ClientTick(g_s);
    }
}

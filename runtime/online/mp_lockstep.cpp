#include "mp_lockstep.h"

#include "../diagnostics.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
static bool SetNonBlocking(socket_t s) { u_long on = 1; return ioctlsocket(s, FIONBIO, &on) == 0; }
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
static constexpr socket_t INVALID_SOCKET = -1;
static bool SetNonBlocking(socket_t s) { return fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK) == 0; }
#endif

namespace
{
    constexpr uint32_t MAGIC = 0x32534C43;  // "CLS2"
    constexpr int INPUTS = 32, SUMS = 4;    // repeated in every packet: a lost one costs nothing
    constexpr int CHECK_REPORT = 30;        // log every this many matching checksums

    struct Packet  // little-endian on every machine the port runs on
    {
        uint32_t magic;
        uint8_t ready, delay, count, sums;
        int32_t first;  // the step of pads[0]
        XINPUT_GAMEPAD pads[INPUTS];
        int32_t sumSteps[SUMS];
        uint64_t sumValues[SUMS];
    };

    int EnvInt(const char* name, int fallback)
    {
        const char* e = getenv(name);
        return e && *e ? atoi(e) : fallback;
    }

    socket_t g_socket = INVALID_SOCKET;
    sockaddr_in g_peer{};
    bool g_havePeer = false, g_peerReady = false, g_lost = false;
    int g_delay = 6;
    std::map<int, XINPUT_GAMEPAD> g_mine, g_theirs;  // by step
    std::map<int, uint64_t> g_mySums, g_theirSums;
    int g_checked = 0, g_desynced = 0;
    std::set<int> g_compared;  // each checksum arrives several times
    std::vector<std::pair<std::chrono::steady_clock::time_point, Packet>> g_delayed;  // a simulated lag

    bool Open()
    {
        if (g_socket != INVALID_SOCKET)
            return true;
#ifdef _WIN32
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
        bool host = mp::lockstep::Player() == 0;
        g_delay = EnvInt("CRASH_LOCKSTEP_DELAY", 6);
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_ANY);
        local.sin_port = htons(uint16_t(host ? EnvInt("CRASH_LOCKSTEP_PORT", 47900) : 0));
        g_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (g_socket == INVALID_SOCKET || bind(g_socket, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0 || !SetNonBlocking(g_socket))
        {
            Log("[lockstep] no UDP socket");
            return false;
        }
        if (!host)
        {
            const char* e = getenv("CRASH_LOCKSTEP_PEER");
            std::string peer = e && *e ? e : "127.0.0.1:47900";
            size_t colon = peer.rfind(':');
            g_peer.sin_family = AF_INET;
            g_peer.sin_port = htons(uint16_t(colon == std::string::npos ? 47900 : atoi(peer.c_str() + colon + 1)));
            if (inet_pton(AF_INET, peer.substr(0, colon).c_str(), &g_peer.sin_addr) != 1)
            {
                Log("[lockstep] CRASH_LOCKSTEP_PEER is not an ip:port: %s", peer.c_str());
                return false;
            }
            g_havePeer = true;
        }
        return true;
    }

    void Transmit(const Packet& p)
    {
        sendto(g_socket, reinterpret_cast<const char*>(&p), sizeof(p), 0, reinterpret_cast<sockaddr*>(&g_peer), sizeof(g_peer));
    }

    void Flush()
    {
        auto now = std::chrono::steady_clock::now();
        for (auto it = g_delayed.begin(); it != g_delayed.end();)
            if (it->first <= now)
            {
                Transmit(it->second);
                it = g_delayed.erase(it);
            }
            else
                ++it;
    }

    // The latest pads and checksums of this side.
    void Send(bool ready)
    {
        Flush();
        if (!g_havePeer)
            return;
        Packet p{};
        p.magic = MAGIC;
        p.ready = ready;
        p.delay = uint8_t(g_delay);
        if (!g_mine.empty())
        {
            auto it = g_mine.end();
            for (int n = 0; n < INPUTS && it != g_mine.begin(); ++n)
                --it;
            p.first = it->first;
            for (; it != g_mine.end(); ++it)
                p.pads[p.count++] = it->second;
        }
        for (auto it = g_mySums.rbegin(); it != g_mySums.rend() && p.sums < SUMS; ++it, ++p.sums)
        {
            p.sumSteps[p.sums] = it->first;
            p.sumValues[p.sums] = it->second;
        }
        static const int lag = EnvInt("CRASH_LOCKSTEP_LAG", 0), jitter = EnvInt("CRASH_LOCKSTEP_JITTER", 0),
                         loss = EnvInt("CRASH_LOCKSTEP_LOSS", 0);
        if (loss && rand() % 100 < loss)
            return;
        if (lag || jitter)
            g_delayed.push_back({std::chrono::steady_clock::now() + std::chrono::milliseconds(lag + (jitter ? rand() % jitter : 0)), p});
        else
            Transmit(p);
    }

    void Compare(int step)
    {
        auto mine = g_mySums.find(step);
        auto theirs = g_theirSums.find(step);
        if (mine == g_mySums.end() || theirs == g_theirSums.end() || !g_compared.insert(step).second)
            return;
        if (mine->second != theirs->second)
        {
            if (!g_desynced++)
                Log("[lockstep] DESYNC at step %d: %016llX here, %016llX there", step,
                    static_cast<unsigned long long>(mine->second), static_cast<unsigned long long>(theirs->second));
        }
        else if (++g_checked % CHECK_REPORT == 0)
            Log("[lockstep] step %d: %d checksums equal, %d different", step, g_checked, g_desynced);
    }

    void Receive()
    {
        Flush();
        Packet p;
        sockaddr_in from{};
        socklen_t length = sizeof(from);
        while (recvfrom(g_socket, reinterpret_cast<char*>(&p), sizeof(p), 0, reinterpret_cast<sockaddr*>(&from), &length) == int(sizeof(p)))
        {
            length = sizeof(from);
            if (p.magic != MAGIC || p.count > INPUTS || p.sums > SUMS)
                continue;
            if (!g_havePeer)  // the host takes the first that knocks, and only that one afterwards
            {
                g_peer = from;
                g_havePeer = true;
            }
            else if (from.sin_addr.s_addr != g_peer.sin_addr.s_addr || from.sin_port != g_peer.sin_port)
                continue;
            g_peerReady |= p.ready != 0;
            if (mp::lockstep::Player() == 1 && p.delay)
                g_delay = p.delay;
            for (int i = 0; i < p.count; ++i)
                g_theirs.emplace(p.first + i, p.pads[i]);
            for (int i = 0; i < p.sums; ++i)
                if (g_theirSums.emplace(p.sumSteps[i], p.sumValues[i]).second)
                    Compare(p.sumSteps[i]);
        }
    }
}

namespace mp::lockstep
{
    bool Enabled()
    {
        static const bool on = [] {
            const char* e = getenv("CRASH_LOCKSTEP");
            return e && (!strcmp(e, "host") || !strcmp(e, "join"));
        }();
        return on;
    }

    int Player()
    {
        static const int player = [] {
            const char* e = getenv("CRASH_LOCKSTEP");
            return e && !strcmp(e, "join") ? 1 : 0;
        }();
        return player;
    }

    int Delay() { return g_delay; }

    bool WaitForPeer()
    {
        if (!Open())
            return false;
        Log("[lockstep] player %d in the level, waiting for the other", Player() + 1);
        auto start = std::chrono::steady_clock::now();
        while (!g_peerReady)
        {
            if (std::chrono::steady_clock::now() - start > std::chrono::minutes(2))
            {
                Log("[lockstep] nobody came");
                g_lost = true;
                return false;
            }
            Send(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            Receive();
        }
        // A few more, for the other side to hear it: it may be the one that was waiting less.
        for (int i = 0; i < 10; ++i)
        {
            Send(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        Log("[lockstep] both in: %d steps of delay", g_delay);
        return true;
    }

    void Exchange(int step, const XINPUT_GAMEPAD& local, XINPUT_GAMEPAD (&pads)[2])
    {
        pads[0] = {};
        pads[1] = {};
        if (g_lost)
        {
            pads[Player()] = local;
            return;
        }
        if (step == 0)
            for (int s = 0; s < g_delay; ++s)
                g_mine.emplace(s, XINPUT_GAMEPAD{}), g_theirs.emplace(s, XINPUT_GAMEPAD{});
        g_mine.emplace(step + g_delay, local);
        Send(true);
        Receive();
        auto start = std::chrono::steady_clock::now(), sent = start;
        while (!g_theirs.count(step))
        {
            auto now = std::chrono::steady_clock::now();
            if (now - start > std::chrono::seconds(10))
            {
                Log("[lockstep] the other side is gone at step %d", step);
                g_lost = true;
                return;
            }
            if (now - sent > std::chrono::milliseconds(10))
            {
                Send(true);
                sent = now;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            Receive();
        }
        static int waits = 0;
        static int64_t waited = 0;
        waited += std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
        if (++waits % 600 == 0)
        {
            Log("[lockstep] step %d: waited %.1f ms a step for the other side", step, waited / 600 / 1000.0);
            waited = 0;
        }
        pads[Player()] = g_mine[step];
        pads[1 - Player()] = g_theirs[step];
        // Nothing older than what the other side can still ask for.
        while (!g_mine.empty() && g_mine.begin()->first < step - 4 * INPUTS)
            g_mine.erase(g_mine.begin());
        while (!g_theirs.empty() && g_theirs.begin()->first < step)
            g_theirs.erase(g_theirs.begin());
    }

    void Checksum(int step, uint64_t sum)
    {
        g_mySums.emplace(step, sum);
        Compare(step);
        while (g_mySums.size() > 64)
            g_mySums.erase(g_mySums.begin());
        while (g_theirSums.size() > 64)
            g_theirSums.erase(g_theirSums.begin());
    }
}

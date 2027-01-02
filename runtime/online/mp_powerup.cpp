#include "mp_powerup.h"
#include "mp.h"
#include "../diagnostics.h"
#include "../kernel/memory.h"
#include <ppc_config.h>
#include "../cpu/ppc_registers.h"

#include <cstring>
#include <vector>

// The game's freejack: CCrash-side function sub_821529A0(crash = r3, actor = r4). It starts the power-up when
// the Crash has none and sets the timer to 12 on every call (the golden mask's pickup).
extern "C" PPC_FUNC(__imp__sub_821529A0);

namespace
{
    // The Route of the last Tick: the hook below needs it (it runs inside the game, without a Route).
    mp::powerup::Route g_route;
    bool g_routeSet = false;
    // The game started a power-up on this machine's player; Tick sends it.
    bool g_started = false;
    uint64_t g_lastSent = 0;

    struct Pending
    {
        uint32_t slot;
        uint32_t ms;
    };
    std::vector<Pending> g_pending;  // one per slot: the latest

    // A player's slot to its game player index on this machine, and back (mp_net.cpp's LocalIndex: this
    // machine's player is index 0, the others follow in slot order on 1-7).
    uint32_t LocalIndex(uint32_t mine, uint32_t slot) { return slot == mine ? 0 : slot < mine ? slot + 1 : slot; }

    bool GuestPointer(uint32_t p) { return (p >= 0x40000000 && p < 0x7F000000) || (p >= 0xA0000000 && p < 0xC0000000); }

    float LoadF(uint32_t guest)
    {
        uint32_t bits = LoadBE32(guest);
        float f;
        memcpy(&f, &bits, 4);
        return f;
    }

    void StoreF(uint32_t guest, float f)
    {
        uint32_t bits;
        memcpy(&bits, &f, 4);
        StoreBE32(guest, bits);
    }

    // The actor the game passes as r4 for a player: its Crash's actor (mp_net.cpp's PlayerActor).
    uint32_t PlayerActor(uint32_t index)
    {
        uint32_t crash = mp::PlayerCrash(index);
        uint32_t physics = crash ? LoadBE32(crash + 0xDC) : 0;
        uint32_t actor = GuestPointer(physics) ? LoadBE32(physics + 96) : 0;
        return GuestPointer(actor) ? actor : 0;
    }

    // Seconds left on a Crash's timer, in ms (0 if none or not running).
    uint32_t MillisLeft(uint32_t crash)
    {
        float left = LoadF(crash + mp::powerup::TIMER_OFFSET);
        if (!(left > 0.0f))
            return 0;
        float ms = left * 1000.0f;
        return ms > 1.0e7f ? 10000000u : uint32_t(ms);
    }

    void Send(const mp::powerup::Route& r, uint32_t ms)
    {
        uint8_t data[mp::powerup::PAYLOAD];
        data[0] = uint8_t(r.mySlot);
        data[1] = uint8_t(ms >> 24);
        data[2] = uint8_t(ms >> 16);
        data[3] = uint8_t(ms >> 8);
        data[4] = uint8_t(ms);
        if (!r.host)
        {
            mp::net::SendEvent(0, mp::powerup::EVENT_POWERUP, data, sizeof(data));
            return;
        }
        for (uint32_t k = 1; k < r.players && k < mp::MAX_PLAYERS; ++k)
            mp::net::SendEvent(k, mp::powerup::EVENT_POWERUP, data, sizeof(data));
    }

    // Gives a remote player the power-up the game would give it: the game's own function starts it (its
    // messages make the blue leg), then the timer is set to what the sender had left.
    void Apply(PPCContext& ctx, uint8_t* base, const mp::powerup::Route& r, const Pending& p)
    {
        uint32_t index = LocalIndex(r.mySlot, p.slot);
        uint32_t crash = mp::PlayerCrash(index);
        if (!GuestPointer(crash) || !mp::PlayerOnFoot(index))
            return;
        uint32_t actor = PlayerActor(index);
        if (MillisLeft(crash) == 0 && actor)
        {
            PPCContext call = ctx;
            call.r3.u64 = crash;
            call.r4.u64 = actor;
            // The original, not the hook below: this is not a pickup of this machine's player.
            __imp__sub_821529A0(call, base);
        }
        StoreF(crash + mp::powerup::TIMER_OFFSET, float(p.ms) / 1000.0f);
        if (mp::Trace())
            Log("[mp][powerup] slot %u: %u ms", p.slot + 1, p.ms);
    }
}

namespace mp::powerup
{
    void Tick(PPCContext& ctx, uint8_t* base, const Route& route)
    {
        g_route = route;
        g_routeSet = true;
        if (!mp::Online())
            return;

        for (const Pending& p : g_pending)
            Apply(ctx, base, route, p);
        g_pending.clear();

        uint32_t crash = mp::PlayerCrash(0);
        if (!GuestPointer(crash))
        {
            g_started = false;
            return;
        }
        uint32_t ms = MillisLeft(crash);
        uint64_t now = mp::NowMs();
        if (ms > 0 && (g_started || now - g_lastSent >= RESYNC_MS))
        {
            Send(route, ms);
            g_lastSent = now;
            if (g_started && mp::Trace())
                Log("[mp][powerup] sent %u ms", ms);
        }
        g_started = false;
    }

    void Receive(const Route& route, uint32_t from, const uint8_t* data, size_t size)
    {
        if (size < PAYLOAD)
            return;
        uint32_t slot = data[0];
        uint32_t ms = (uint32_t(data[1]) << 24) | (uint32_t(data[2]) << 16) | (uint32_t(data[3]) << 8) | data[4];
        if (slot >= route.players || slot >= MAX_PLAYERS || slot == route.mySlot || ms == 0 || ms > 600000)
            return;
        // A client speaks for its own player only; the host forwards those and nothing else.
        if (route.host && slot != from)
            return;
        if (!route.host && from != 0)
            return;

        bool replaced = false;
        for (Pending& p : g_pending)
            if (p.slot == slot)
            {
                p.ms = ms;
                replaced = true;
            }
        if (!replaced)
            g_pending.push_back({ slot, ms });

        if (route.host)
            for (uint32_t k = 1; k < route.players && k < MAX_PLAYERS; ++k)
                if (k != from)
                    mp::net::SendEvent(k, EVENT_POWERUP, data, PAYLOAD);
    }
}

// The game's freejack: r3 = the Crash, r4 = its actor. A pickup of this machine's own player is sent to the
// others once Tick runs (the same frame). A pickup of another player (the host's ApplyPickups on a client's
// copy) is not sent: that client sent its own.
PPC_FUNC(sub_821529A0)
{
    uint32_t crash = ctx.r3.u32;
    __imp__sub_821529A0(ctx, base);
    if (!g_routeSet || !mp::Online() || crash != mp::PlayerCrash(0))
        return;
    g_started = true;
    if (mp::Trace())
        Log("[mp][powerup] started on this machine");
}

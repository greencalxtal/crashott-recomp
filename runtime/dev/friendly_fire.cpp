#include "friendly_fire.h"
#include "../diagnostics.h"
#include "../kernel/memory.h"
#include "../online/mp.h"
#include "../settings/settings.h"

#include <cstdlib>
#include <cstring>

namespace friendly
{
    namespace
    {
        constexpr uint32_t BEHAVIOUR_ACTOR = 28;  // a damageable behaviour's actor (the victim)
        constexpr int LOG_BLOCKED = 20;
        int blockedLogged = 0;
    }

    bool Allowed()
    {
        if (int host = mp::HostFriendlyFire(); host >= 0)
            return host != 0;
        if (const char* env = getenv("CRASH_FRIENDLY_FIRE"))
            return strcmp(env, "0") != 0;
        return settings::Get().friendlyFire;
    }

    bool Blocks(uint32_t damageable, uint32_t damager, double delta)
    {
        if (!damageable || mp::ApplyingHostState())
            return false;
        int victim = mp::OwnerOf(LoadBE32(damageable + BEHAVIOUR_ACTOR));
        if (victim < 0)
            return false;
        int attacker = mp::OwnerOf(damager);
        if (attacker < 0 || attacker == victim)
            return false;
        if (Allowed())
            return false;
        if (blockedLogged < LOG_BLOCKED)
        {
            blockedLogged++;
            Log("[game] friendly fire: blocked %.2f from player %d to player %d", -delta, attacker + 1, victim + 1);
        }
        return true;
    }
}

// The machine's IPv4 interfaces through getifaddrs (mp_addresses.h). Linux and Android.
#include "mp_addresses.h"

#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>

namespace mp::addresses
{
    std::vector<Interface> System()
    {
        std::vector<Interface> out;
        ifaddrs* list = nullptr;
        if (getifaddrs(&list) != 0)
            return out;
        for (ifaddrs* a = list; a; a = a->ifa_next)
        {
            if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET)
                continue;
            uint32_t ip = ntohl(reinterpret_cast<const sockaddr_in*>(a->ifa_addr)->sin_addr.s_addr);
            bool up = (a->ifa_flags & IFF_UP) && (a->ifa_flags & IFF_RUNNING);
            out.push_back({ a->ifa_name, ip, up });
        }
        freeifaddrs(list);
        return out;
    }
}

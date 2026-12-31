// Which of the machine's addresses to offer in an invite code (mp_addresses.h). Pure: no system calls.
#include "mp_addresses.h"

#include <algorithm>
#include <cctype>

namespace
{
    // A unicast address a friend could reach: not 0.0.0.0, loopback, link-local, multicast or broadcast.
    bool Usable(uint32_t ip)
    {
        return ip != 0 && (ip >> 24) != 127 && (ip >> 16) != 0xA9FE && ip < 0xE0000000u;
    }

    // Private LANs: 192.168/16, 10/8 and 172.16/12.
    bool Lan(uint32_t ip)
    {
        return (ip >> 16) == 0xC0A8 || (ip >> 24) == 10 || (ip >> 20) == 0xAC1;
    }

    // Docker, virtual machines and WSL, by interface name (any case).
    bool Virtual(std::string name)
    {
        for (char& c : name)
            c = (char)std::tolower((unsigned char)c);
        static const char* const starts[] = { "docker", "br-", "veth", "virbr", "vmnet", "vboxnet", "lxc", "cni", "podman" };
        static const char* const contains[] = { "virtualbox", "vmware", "hyper-v", "vethernet", "wsl" };
        for (const char* s : starts)
            if (name.starts_with(s))
                return true;
        for (const char* s : contains)
            if (name.find(s) != std::string::npos)
                return true;
        return false;
    }

    bool Known(const std::vector<uint32_t>& list, uint32_t ip)
    {
        return std::find(list.begin(), list.end(), ip) != list.end();
    }
}

namespace mp::addresses
{
    std::vector<uint32_t> Select(const std::vector<Interface>& interfaces, uint32_t publicIp)
    {
        if (!Usable(publicIp))
            publicIp = 0;

        // Three groups, each in the order of the input: private LANs, other real networks (VPNs too), and
        // virtual ones. The public address is pinned, so it stays even when the list is cut.
        std::vector<uint32_t> lan, real, virt;
        for (const Interface& nic : interfaces)
        {
            if (!nic.up || !Usable(nic.ip) || nic.ip == publicIp)
                continue;
            if (Known(lan, nic.ip) || Known(real, nic.ip) || Known(virt, nic.ip))
                continue;
            if (Virtual(nic.name))
                virt.push_back(nic.ip);
            else if (Lan(nic.ip))
                lan.push_back(nic.ip);
            else
                real.push_back(nic.ip);
        }
        real.insert(real.begin(), lan.begin(), lan.end());

        // Cut the virtual ones first, then the tail of the real ones.
        size_t room = MAX_ADDRESSES - (publicIp ? 1 : 0);
        size_t realKept = std::min(real.size(), room);
        size_t virtKept = std::min(virt.size(), room - realKept);

        std::vector<uint32_t> out(real.begin(), real.begin() + realKept);
        if (publicIp)
            out.push_back(publicIp);
        out.insert(out.end(), virt.begin(), virt.begin() + virtKept);
        return out;
    }
}

#pragma once
// The IPv4 addresses a hosted session can be joined on (the invite code, mp_lobby.cpp): the machine's up
// interfaces, minus loopback, link-local and multicast, in the order a friend should try them.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mp::addresses
{
    struct Interface
    {
        std::string name;
        uint32_t ip;  // host byte order
        bool up;
    };

    constexpr size_t MAX_ADDRESSES = 6;

    std::vector<Interface> System();  // this machine's IPv4 interfaces (mp_addresses_posix / _win32.cpp)
    // The addresses to offer, best first, at most MAX_ADDRESSES. publicIp 0 means none; it is never cut.
    std::vector<uint32_t> Select(const std::vector<Interface>& interfaces, uint32_t publicIp);
}

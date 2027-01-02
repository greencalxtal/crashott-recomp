#pragma once
// Invite codes (mp_lobby.h): one code carries every IPv4 address a host can be reached at, its port and the
// session's low 16 bits. Pure: no sockets, no game. The text is not trusted: Parse checks the length, the
// checksum and the ranges before anything is used.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mp::code
{
    constexpr uint16_t DEFAULT_PORT = 47810;  // mp::lobby::DEFAULT_PORT: a code leaves the port out

    struct Invite
    {
        uint16_t session = 0;  // the host's session id, low 16 bits (none for an address typed by hand)
        uint16_t port = DEFAULT_PORT;
        std::vector<uint32_t> addresses;  // IPv4, host byte order: 1 to 6
    };

    // The code: "XXXX-XXXX-..." (Crockford base 32, groups of 4). "" when there are no addresses or more than six.
    std::string Encode(const Invite& invite);

    enum class Kind { Code, Address, NoDots, Newer, Bad };

    struct Parsed
    {
        Kind kind = Kind::Bad;
        Invite invite;
        bool hasSession = false;  // Code only
    };

    // Typed or pasted text, at most 128 characters. Codes: case, '-' and spaces do not matter; O is 0, I and L are 1.
    // Address: "192.168.0.10" or "192.168.0.10:47810", nothing else. NoDots: digits only, or digits and ':'.
    // Newer: a code of another version with a good checksum. Anything else is Bad.
    Parsed Parse(const std::string& text);
}

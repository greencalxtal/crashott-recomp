// Invite codes (mp_code.h).
//
// Bits, most significant first: version (4) = 1, has a port (1), addresses (3), session (16), [port (16) when
// it is not 47810], 32 per address, then the checksum: the low bits of CRC-32 over the bits before it, as many
// as make the whole a multiple of 5 and never fewer than 16 (16 to 20). Five bits a letter.

#include "mp_code.h"

#include <cctype>
#include <string_view>

namespace mp::code
{
    namespace
    {
        constexpr uint32_t VERSION = 1;
        constexpr size_t MAX_TEXT = 128;
        constexpr std::string_view ALPHABET = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";  // Crockford

        using Bits = std::vector<uint8_t>;  // one 0 or 1 a element

        void Put(Bits& bits, uint32_t value, size_t count)
        {
            for (size_t i = count; i-- > 0;)
                bits.push_back(uint8_t((value >> i) & 1));
        }

        uint32_t Get(const Bits& bits, size_t at, size_t count)
        {
            uint32_t value = 0;
            for (size_t i = 0; i < count; i++)
                value = value << 1 | bits[at + i];
            return value;
        }

        uint32_t Low(size_t count) { return count >= 32 ? ~0u : (1u << count) - 1; }

        // CRC-32 (IEEE, as zlib) of the first `count` bits, packed most significant first, padded with zeros.
        uint32_t Crc(const Bits& bits, size_t count)
        {
            uint32_t crc = 0xFFFFFFFFu;
            for (size_t at = 0; at < count; at += 8)
            {
                uint32_t byte = 0;
                for (size_t i = 0; i < 8; i++)
                    byte = byte << 1 | (at + i < count ? bits[at + i] : 0);
                crc ^= byte;
                for (int k = 0; k < 8; k++)
                    crc = crc & 1 ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
            }
            return ~crc;
        }

        // The checksum's length after `base` bits: the least, from 16 up, that makes a multiple of 5.
        size_t SumBits(size_t base)
        {
            size_t sum = 16;
            while ((base + sum) % 5)
                sum++;
            return sum;
        }

        size_t BaseBits(bool hasPort, size_t addresses)
        {
            return 4 + 1 + 3 + 16 + (hasPort ? 16 : 0) + 32 * addresses;
        }

        // Upper case, no '-' or spaces, O as 0, I and L as 1.
        std::string Normalize(const std::string& raw)
        {
            std::string out;
            for (char c : raw)
            {
                if (c == '-' || std::isspace(uint8_t(c)))
                    continue;
                char u = char(std::toupper(uint8_t(c)));
                if (u == 'O')
                    u = '0';
                else if (u == 'I' || u == 'L')
                    u = '1';
                out += u;
            }
            return out;
        }

        // A decimal number of 1 to 5 digits, no leading zero, at most max.
        bool Decimal(const std::string& text, uint32_t max, uint32_t& value)
        {
            if (text.empty() || text.size() > 5 || (text.size() > 1 && text[0] == '0'))
                return false;
            value = 0;
            for (char c : text)
            {
                if (!std::isdigit(uint8_t(c)))
                    return false;
                value = value * 10 + uint32_t(c - '0');
            }
            return value <= max;
        }

        // "a.b.c.d" or "a.b.c.d:port", spaces only at its ends.
        Parsed ParseAddress(const std::string& raw)
        {
            Parsed out;
            size_t first = raw.find_first_not_of(" \t"), last = raw.find_last_not_of(" \t");
            if (first == std::string::npos)
                return out;
            std::string text = raw.substr(first, last - first + 1);
            size_t colon = text.find(':');
            std::string dotted = text.substr(0, colon);
            uint32_t ip = 0;
            size_t at = 0;
            for (int i = 0; i < 4; i++)
            {
                size_t end = i < 3 ? dotted.find('.', at) : dotted.size();
                uint32_t octet = 0;
                if (end == std::string::npos || !Decimal(dotted.substr(at, end - at), 255, octet))
                    return out;
                ip = ip << 8 | octet;
                at = end + 1;
            }
            uint32_t port = DEFAULT_PORT;
            if (colon != std::string::npos && (!Decimal(text.substr(colon + 1), 65535, port) || port == 0))
                return out;
            if (ip == 0 || ip >= 0xE0000000u)  // not 0.0.0.0, nor multicast or reserved (224 and up)
                return out;
            out.kind = Kind::Address;
            out.invite.addresses = { ip };
            out.invite.port = uint16_t(port);
            return out;
        }

        Parsed ParseCode(const std::string& text)
        {
            Parsed out;
            Bits bits;
            for (char c : text)
            {
                size_t value = ALPHABET.find(c);
                if (value == std::string_view::npos)
                    return out;
                Put(bits, uint32_t(value), 5);
            }
            size_t total = bits.size();
            if (total < 4 + 1 + 3 + 16)
                return out;
            uint32_t version = Get(bits, 0, 4);
            if (version == VERSION)
            {
                bool hasPort = Get(bits, 4, 1);
                size_t addresses = Get(bits, 5, 3);
                if (addresses < 1 || addresses > 6)
                    return out;
                size_t base = BaseBits(hasPort, addresses), sum = SumBits(base);
                if (total != base + sum || (Crc(bits, base) & Low(sum)) != Get(bits, base, sum))
                    return out;
                out.invite.session = uint16_t(Get(bits, 8, 16));
                size_t at = 24;
                if (hasPort)
                {
                    out.invite.port = uint16_t(Get(bits, at, 16));
                    at += 16;
                    if (out.invite.port == 0)
                        return out;
                }
                for (size_t i = 0; i < addresses; i++, at += 32)
                {
                    uint32_t ip = Get(bits, at, 32);
                    if (ip == 0)
                        return out;
                    out.invite.addresses.push_back(ip);
                }
                out.kind = Kind::Code;
                out.hasSession = true;
                return out;
            }
            // Another version: its layout is not known here, only its checksum is checked.
            for (size_t sum = 16; sum <= 20 && total >= sum + 24; sum++)
            {
                size_t base = total - sum;
                if (SumBits(base) == sum && (Crc(bits, base) & Low(sum)) == Get(bits, base, sum))
                {
                    out.kind = Kind::Newer;
                    return out;
                }
            }
            return out;
        }
    }

    std::string Encode(const Invite& invite)
    {
        size_t addresses = invite.addresses.size();
        if (addresses < 1 || addresses > 6)
            return {};
        bool hasPort = invite.port != DEFAULT_PORT;
        Bits bits;
        Put(bits, VERSION, 4);
        Put(bits, hasPort, 1);
        Put(bits, uint32_t(addresses), 3);
        Put(bits, invite.session, 16);
        if (hasPort)
            Put(bits, invite.port, 16);
        for (uint32_t ip : invite.addresses)
            Put(bits, ip, 32);
        size_t base = bits.size(), sum = SumBits(base);
        Put(bits, Crc(bits, base) & Low(sum), sum);
        std::string out;
        for (size_t at = 0; at < bits.size(); at += 5)
        {
            if (at && at % 20 == 0)
                out += '-';
            out += ALPHABET[Get(bits, at, 5)];
        }
        return out;
    }

    Parsed Parse(const std::string& text)
    {
        if (text.size() > MAX_TEXT)
            return {};
        if (text.find('.') != std::string::npos)
            return ParseAddress(text);
        std::string s = Normalize(text);
        bool digitsOnly = true, colons = false;
        size_t count = 0;
        for (char c : s)
        {
            if (c == ':')
                colons = true;
            else if (std::isdigit(uint8_t(c)))
                count++;
            else
                digitsOnly = false;
        }
        if (digitsOnly && count && (s.size() <= 12 || colons))
        {
            Parsed out;
            out.kind = Kind::NoDots;
            return out;
        }
        return ParseCode(s);
    }
}

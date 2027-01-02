// The machine's IPv4 interfaces through GetAdaptersAddresses (mp_addresses.h).
#include "mp_addresses.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

namespace
{
    // Names are shown ASCII-only in the log; anything else becomes '?'.
    std::string Ascii(const wchar_t* text)
    {
        std::string out;
        for (; text && *text; ++text)
            out += *text < 128 ? (char)*text : '?';
        return out;
    }
}

namespace mp::addresses
{
    std::vector<Interface> System()
    {
        std::vector<Interface> out;
        std::vector<unsigned char> buffer;
        ULONG size = 15000, error = ERROR_BUFFER_OVERFLOW;
        for (int attempt = 0; attempt < 3 && error == ERROR_BUFFER_OVERFLOW; ++attempt)
        {
            buffer.resize(size);
            error = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &size);
        }
        if (error != NO_ERROR)
            return out;

        for (auto* adapter = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()); adapter; adapter = adapter->Next)
        {
            std::string name = Ascii(adapter->FriendlyName) + " " + Ascii(adapter->Description);
            bool up = adapter->OperStatus == IfOperStatusUp;
            for (auto* unicast = adapter->FirstUnicastAddress; unicast; unicast = unicast->Next)
            {
                if (unicast->Address.lpSockaddr->sa_family != AF_INET)
                    continue;
                uint32_t ip = ntohl(reinterpret_cast<const sockaddr_in*>(unicast->Address.lpSockaddr)->sin_addr.S_un.S_addr);
                out.push_back({ name, ip, up });
            }
        }
        return out;
    }
}

#include "stdafx.h"
#include "matchmaking_resolve.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#endif

bool ResolveServerAddress(std::string_view address, uint32_t &ip, uint32_t &port)
{
#ifdef _WIN32
    // the game already started winsock, but starting it again is harmless
    static const bool s_winsockStarted = []()
    {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();

    if (!s_winsockStarted)
    {
        return false;
    }
#endif

    std::string host{ address };
    port = 27015;

    size_t colon = host.rfind(':');
    if (colon != std::string::npos)
    {
        unsigned long parsed = strtoul(host.c_str() + colon + 1, nullptr, 10);
        if (parsed == 0 || parsed > 65535)
        {
            return false;
        }

        port = static_cast<uint32_t>(parsed);
        host.resize(colon);
    }

    if (host.empty())
    {
        return false;
    }

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;

    addrinfo *result = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &result) != 0 || !result)
    {
        return false;
    }

    const sockaddr_in *addr = reinterpret_cast<const sockaddr_in *>(result->ai_addr);
    ip = ntohl(addr->sin_addr.s_addr);

    freeaddrinfo(result);
    return true;
}

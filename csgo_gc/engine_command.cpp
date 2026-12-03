#include "stdafx.h"
#include "engine_command.h"
#include "platform.h"

#include <mutex>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace EngineCommand
{

namespace
{

struct QueuedCommand
{
    std::string command;
    uint16_t port{};
    std::chrono::steady_clock::time_point due;
    int attempts{};
};

constexpr int MaxAttempts = 10;
constexpr std::chrono::milliseconds RetryDelay{ 500 };
constexpr size_t MaxQueued = 16;

std::mutex s_mutex;
std::deque<QueuedCommand> s_queue;

#ifdef _WIN32
using SocketType = SOCKET;
constexpr SocketType InvalidSocket = INVALID_SOCKET;

void CloseSocket(SocketType s)
{
    closesocket(s);
}

bool StartSockets()
{
    // the game already started winsock, but starting it again is harmless
    static const bool s_started = []()
    {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();

    return s_started;
}
#else
using SocketType = int;
constexpr SocketType InvalidSocket = -1;

void CloseSocket(SocketType s)
{
    close(s);
}

bool StartSockets()
{
    return true;
}
#endif

// sends one line to the game's netcon console server
bool SendLine(uint16_t port, const std::string &command)
{
    if (!StartSockets())
    {
        return false;
    }

    SocketType sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock == InvalidSocket)
    {
        return false;
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);

    bool ok = connect(sock, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) == 0;
    if (ok)
    {
        // same bytes as a console telnet session or the PowerShell test: text + CRLF
        std::string line = command + "\r\n";
        const int size = static_cast<int>(line.size());
        ok = send(sock, line.c_str(), size, 0) == size;
    }

    CloseSocket(sock);
    return ok;
}

}

void Queue(std::string command, uint32_t delayMs, uint16_t netconPort)
{
    if (command.empty() || netconPort == 0)
    {
        return;
    }

    std::lock_guard<std::mutex> lock{ s_mutex };
    if (s_queue.size() >= MaxQueued)
    {
        Platform::Print("EngineCommand: queue full, dropping {}\n", command);
        return;
    }

    QueuedCommand queued;
    queued.command = std::move(command);
    queued.port = netconPort;
    queued.due = std::chrono::steady_clock::now() + std::chrono::milliseconds{ delayMs };
    s_queue.push_back(std::move(queued));
}

void Pump()
{
    std::vector<QueuedCommand> due;

    {
        std::lock_guard<std::mutex> lock{ s_mutex };
        if (s_queue.empty())
        {
            return;
        }

        const auto now = std::chrono::steady_clock::now();
        for (auto it = s_queue.begin(); it != s_queue.end();)
        {
            if (it->due <= now)
            {
                due.push_back(std::move(*it));
                it = s_queue.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    for (QueuedCommand &queued : due)
    {
        if (SendLine(queued.port, queued.command))
        {
            Platform::Print("EngineCommand: ran \"{}\"\n", queued.command);
            continue;
        }

        if (++queued.attempts >= MaxAttempts)
        {
            Platform::Print("EngineCommand: giving up on \"{}\", is the game started with -netconport {}?\n",
                queued.command, queued.port);
            continue;
        }

        queued.due = std::chrono::steady_clock::now() + RetryDelay;

        std::lock_guard<std::mutex> lock{ s_mutex };
        s_queue.push_back(std::move(queued));
    }
}

}

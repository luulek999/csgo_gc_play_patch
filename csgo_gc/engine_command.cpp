#include "stdafx.h"
#include "engine_command.h"
#include "platform.h"

#include <mutex>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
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

#ifdef _WIN32
using SocketType = SOCKET;
constexpr SocketType InvalidSocket = INVALID_SOCKET;

void CloseSocket(SocketType s)
{
    closesocket(s);
}

void SetNonBlocking(SocketType s)
{
    u_long mode = 1;
    ioctlsocket(s, FIONBIO, &mode);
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

void SetNonBlocking(SocketType s)
{
    int flags = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, flags | O_NONBLOCK);
}

bool StartSockets()
{
    return true;
}
#endif

// a connection to the game's netcon server that we keep open for a moment after
// sending, so the game can read the command and we can read what it answers
struct OpenConnection
{
    SocketType sock{ InvalidSocket };
    std::string command;
    std::chrono::steady_clock::time_point closeAt;
};

constexpr int MaxAttempts = 10;
constexpr std::chrono::milliseconds RetryDelay{ 500 };
constexpr std::chrono::milliseconds KeepOpen{ 3000 };
constexpr size_t MaxQueued = 16;

std::mutex s_mutex;
std::deque<QueuedCommand> s_queue;
std::vector<OpenConnection> s_open;

#ifdef _WIN32

std::string Base64(const std::vector<uint8_t> &data)
{
    static const char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    std::string out;
    for (size_t i = 0; i < data.size(); i += 3)
    {
        uint32_t chunk = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < data.size())
        {
            chunk |= static_cast<uint32_t>(data[i + 1]) << 8;
        }

        if (i + 2 < data.size())
        {
            chunk |= static_cast<uint32_t>(data[i + 2]);
        }

        out.push_back(table[(chunk >> 18) & 0x3f]);
        out.push_back(table[(chunk >> 12) & 0x3f]);
        out.push_back(i + 1 < data.size() ? table[(chunk >> 6) & 0x3f] : '=');
        out.push_back(i + 2 < data.size() ? table[chunk & 0x3f] : '=');
    }

    return out;
}

// runs the same PowerShell snippet that works by hand, in a hidden background process.
// it keeps trying for a few seconds in case the game's console port is not ready yet
bool SpawnPowerShell(const QueuedCommand &queued)
{
    // the command ends up inside a PowerShell string, so only allow harmless characters
    for (char c : queued.command)
    {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || c == ' ' || c == '.' || c == ':' || c == '_' || c == '-';
        if (!ok)
        {
            return false;
        }
    }

    const std::string script = std::format(
        "for($i=0;$i -lt 10;$i++){{ try {{ "
        "$c = New-Object Net.Sockets.TcpClient('127.0.0.1',{}); "
        "$w = New-Object IO.StreamWriter($c.GetStream()); "
        "$w.WriteLine('{}'); $w.Flush(); Start-Sleep -Milliseconds 700; $c.Close(); break "
        "}} catch {{ Start-Sleep -Milliseconds 500 }} }}",
        queued.port, queued.command);

    // -EncodedCommand takes the script as base64 of UTF-16LE, which avoids any quoting problems
    std::vector<uint8_t> utf16;
    for (char c : script)
    {
        utf16.push_back(static_cast<uint8_t>(c));
        utf16.push_back(0);
    }

    const std::string encoded = Base64(utf16);

    wchar_t systemDir[MAX_PATH];
    const UINT length = GetSystemDirectoryW(systemDir, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
    {
        return false;
    }

    const std::wstring exe = std::wstring{ systemDir } + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
    const std::wstring commandLine = L"\"" + exe
        + L"\" -NoProfile -NonInteractive -WindowStyle Hidden -ExecutionPolicy Bypass -EncodedCommand "
        + std::wstring{ encoded.begin(), encoded.end() };

    std::vector<wchar_t> buffer(commandLine.begin(), commandLine.end());
    buffer.push_back(0);

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), buffer.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
        nullptr, nullptr, &startup, &process))
    {
        return false;
    }

    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

#endif

// connects to the game's netcon server on 127.0.0.1 and sends one line
bool Send(const QueuedCommand &queued, OpenConnection &connection)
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
    address.sin_port = htons(queued.port);
    inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);

    if (connect(sock, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0)
    {
        CloseSocket(sock);
        return false;
    }

    SetNonBlocking(sock);

    // same bytes as a console telnet session or the PowerShell test: text + CRLF
    const std::string line = queued.command + "\r\n";
    const int size = static_cast<int>(line.size());
    if (send(sock, line.c_str(), size, 0) != size)
    {
        CloseSocket(sock);
        return false;
    }

    connection.sock = sock;
    connection.command = queued.command;
    connection.closeAt = std::chrono::steady_clock::now() + KeepOpen;
    return true;
}

// prints whatever the game wrote back and closes finished connections
void ServiceOpenConnections(std::vector<OpenConnection> &connections)
{
    const auto now = std::chrono::steady_clock::now();

    for (auto it = connections.begin(); it != connections.end();)
    {
        bool close = now >= it->closeAt;

        char buffer[512];
        const int received = static_cast<int>(recv(it->sock, buffer, sizeof(buffer) - 1, 0));
        if (received > 0)
        {
            std::string text;
            for (int i = 0; i < received; i++)
            {
                if (buffer[i] != '\r')
                {
                    text.push_back(buffer[i]);
                }
            }

            Platform::Print("EngineCommand: game answered: {}\n", text);
        }
        else if (received == 0)
        {
            close = true; // the game closed the connection
        }

        if (close)
        {
            CloseSocket(it->sock);
            it = connections.erase(it);
        }
        else
        {
            ++it;
        }
    }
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

    Platform::Print("EngineCommand: queued \"{}\" in {} ms (netcon port {})\n", command, delayMs, netconPort);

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
        if (s_queue.empty() && s_open.empty())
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

    std::vector<OpenConnection> opened;
    std::vector<QueuedCommand> retry;

    for (QueuedCommand &queued : due)
    {
#ifdef _WIN32
        if (SpawnPowerShell(queued))
        {
            Platform::Print("EngineCommand: ran \"{}\" through a hidden PowerShell\n", queued.command);
            continue;
        }
#endif

        OpenConnection connection;
        if (Send(queued, connection))
        {
            Platform::Print("EngineCommand: ran \"{}\"\n", queued.command);
            opened.push_back(std::move(connection));
            continue;
        }

        if (++queued.attempts >= MaxAttempts)
        {
            Platform::Print("EngineCommand: giving up on \"{}\", is the game started with -netconport {}?\n",
                queued.command, queued.port);
            continue;
        }

        queued.due = std::chrono::steady_clock::now() + RetryDelay;
        retry.push_back(std::move(queued));
    }

    std::lock_guard<std::mutex> lock{ s_mutex };

    for (QueuedCommand &queued : retry)
    {
        s_queue.push_back(std::move(queued));
    }

    for (OpenConnection &connection : opened)
    {
        s_open.push_back(std::move(connection));
    }

    ServiceOpenConnections(s_open);
}

}

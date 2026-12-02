#include "stdafx.h"
#include "engine_command.h"
#include "platform.h"

#include <mutex>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace EngineCommand
{

namespace
{

struct QueuedCommand
{
    std::string command;
    std::chrono::steady_clock::time_point due;
    int attempts{};
};

constexpr int MaxAttempts = 10;
constexpr std::chrono::milliseconds RetryDelay{ 500 };
constexpr size_t MaxQueued = 16;

std::mutex s_mutex;
std::deque<QueuedCommand> s_queue;

#ifdef _WIN32

using CreateInterfaceFn = void *(*)(const char *, int *);

// IVEngineClient::ClientCmd_Unrestricted in the CS:GO 1.38.x engine
constexpr size_t ClientCmdUnrestrictedIndex = 114;

void *s_engineClient;

bool ResolveEngineClient()
{
    if (s_engineClient)
    {
        return true;
    }

    HMODULE engine = GetModuleHandleA("engine.dll");
    if (!engine)
    {
        return false;
    }

    auto createInterface = reinterpret_cast<CreateInterfaceFn>(GetProcAddress(engine, "CreateInterface"));
    if (!createInterface)
    {
        return false;
    }

    for (const char *name : { "VEngineClient014", "VEngineClient015", "VEngineClient013" })
    {
        int returnCode = 0;
        void *iface = createInterface(name, &returnCode);
        if (iface)
        {
            s_engineClient = iface;
            Platform::Print("EngineCommand: using {}\n", name);
            return true;
        }
    }

    return false;
}

bool RunCommand(const char *command)
{
#if defined(_MSC_VER) && !defined(_WIN64)
    using ClientCmdFn = void(__thiscall *)(void *, const char *);

    if (!ResolveEngineClient())
    {
        return false;
    }

    void **vtable = *reinterpret_cast<void ***>(s_engineClient);
    auto clientCmd = reinterpret_cast<ClientCmdFn>(vtable[ClientCmdUnrestrictedIndex]);
    if (!clientCmd)
    {
        return false;
    }

    clientCmd(s_engineClient, command);
    return true;
#else
    (void)command;
    return false; // only the 32-bit Windows client is supported
#endif
}

#else

bool RunCommand(const char *)
{
    return false;
}

#endif

}

void Queue(std::string command, uint32_t delayMs)
{
    if (command.empty())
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
        if (RunCommand(queued.command.c_str()))
        {
            Platform::Print("EngineCommand: ran \"{}\"\n", queued.command);
            continue;
        }

        if (++queued.attempts >= MaxAttempts)
        {
            Platform::Print("EngineCommand: giving up on \"{}\"\n", queued.command);
            continue;
        }

        queued.due = std::chrono::steady_clock::now() + RetryDelay;

        std::lock_guard<std::mutex> lock{ s_mutex };
        s_queue.push_back(std::move(queued));
    }
}

}

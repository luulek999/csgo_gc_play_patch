#pragma once

#include <cstdint>
#include <string>

namespace EngineCommand
{

// queue a console command to be run by the game after delayMs milliseconds.
// safe to call from any thread
void Queue(std::string command, uint32_t delayMs);

// run the commands that are due. only call this from the game's main thread
void Pump();

}

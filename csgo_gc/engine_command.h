#pragma once

#include <cstdint>
#include <string>

namespace EngineCommand
{

// queue a console command for the game. it is delivered through the game's own
// "-netconport" console server on 127.0.0.1, so the game has to be started with
// -netconport <port>. safe to call from any thread
void Queue(std::string command, uint32_t delayMs, uint16_t netconPort);

// deliver the commands that are due. call this regularly (once per frame is fine)
void Pump();

}

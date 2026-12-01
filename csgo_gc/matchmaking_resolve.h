#pragma once

#include <string_view>

// "host:port" -> IPv4 address (host byte order) and port. host can be an IPv4 address
// or a name (for example a playit.gg address). the port defaults to 27015
bool ResolveServerAddress(std::string_view address, uint32_t &ip, uint32_t &port);

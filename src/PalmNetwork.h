#pragma once

#include <cstdint>

namespace frondSync {

// The computer's IPv4 address in host byte order. Zero uses Frond's default.
void SetPalmNetworkHostAddress(uint32_t address);

}

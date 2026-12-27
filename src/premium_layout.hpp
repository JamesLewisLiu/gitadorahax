#pragma once

#include <cstdint>

namespace premium_layout {
// Returns the first incompatible component, or nullptr if the loaded M32-007
// image supports the requested path. Extended transfer also requires capture.
const char* delta_error(const std::uint8_t* image, bool with_transfer);
}

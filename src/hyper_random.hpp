#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace hyper_random {
// Return the expanded cache image, or an empty string for an already updated pack.
// Reject unknown archives before enabling the extra UI row.
std::string options(std::string_view language, const std::string& archive);
void install(std::uint8_t* image, bool legacy, void (*prepare_options)(bool fuzz));
}

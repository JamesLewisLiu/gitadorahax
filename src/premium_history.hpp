#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace premium_history {
constexpr unsigned native_rounds = 20;
constexpr unsigned max_rounds = 64;
using Row = std::array<std::uint8_t, 832>;
using History = std::array<std::vector<Row>, 2>;

// Caller supplies the verified game module and enables the hooks as a group.
bool install(std::uint8_t* game, unsigned limit = max_rounds, bool cycle_timer = true);
void uninstall();
struct Capture {
    History players;
    std::array<std::vector<unsigned>, 2> stage_numbers;
    std::uint64_t generation = 0;
};
Capture capture();
History snapshot();
}

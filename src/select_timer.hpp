#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace select_timer {

// All offsets are relative to the start of the game's .text section.
// Builds predating PREMIUM FREE use -1 for mode.
struct Target {
    size_t update;
    int64_t mode;
    size_t tick;
    size_t caller_return;
    int64_t pane;
};

struct SongSelectClock {
    const void* return_address{};
    const volatile int32_t* active_pane{};
    const volatile int32_t* premium_mode{};

    bool paused(const void* caller) const {
        return caller == return_address && *active_pane == 0 &&
               (!premium_mode || *premium_mode == 0);
    }
};

std::optional<Target> resolve(std::span<const uint8_t> text);
void install();
} // namespace select_timer

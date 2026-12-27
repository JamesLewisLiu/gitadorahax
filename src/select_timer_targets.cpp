#include "select_timer_pattern.hpp"

namespace select_timer {

std::optional<Target> resolve(std::span<const uint8_t> text) {
    std::optional<Target> result;
    // All supported state dispatchers compare a RIP-relative state to 6.
    // Leave room for the longest caller signature before following references.
    for (size_t pos = 0; pos + 60 <= text.size(); ++pos) {
        if (text[pos] != 0x83 || text[pos + 1] != 0x3d || text[pos + 6] != 6)
            continue;
        for (auto locate :
            {pattern::early_at, pattern::mid_at, pattern::fuzz_at, pattern::late_at}) {
            if (auto candidate = locate(text, pos)) {
                if (result)
                    return std::nullopt;
                result = candidate;
            }
        }
    }
    return result;
}
} // namespace select_timer

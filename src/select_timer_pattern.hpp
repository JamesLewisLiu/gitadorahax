#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <span>

#include "select_timer.hpp"

namespace select_timer::pattern {
using Text = std::span<const uint8_t>;

inline bool bytes(Text text, size_t pos, std::initializer_list<uint8_t> values) {
    return pos <= text.size() && values.size() <= text.size() - pos &&
           std::equal(values.begin(), values.end(), text.begin() + pos);
}

// Read only after checking that the full instruction fits inside .text.
inline int64_t relative(Text text, size_t disp, size_t next) {
    int32_t delta;
    std::memcpy(&delta, text.data() + disp, sizeof(delta));
    return static_cast<int64_t>(next) + delta;
}

inline int64_t relative(Text text, size_t disp) { return relative(text, disp, disp + 4); }

std::optional<int64_t> legacy_active_pane(Text text, size_t state);
std::optional<Target> early_at(Text text, size_t state);
std::optional<Target> mid_at(Text text, size_t state);
std::optional<Target> fuzz_at(Text text, size_t state);
std::optional<Target> late_at(Text text, size_t state);
} // namespace select_timer::pattern

#pragma once

#include "premium_history.hpp"
#include <optional>

namespace premium_stage {
struct Score {
    std::uint64_t date_ms, meter;
    std::int32_t musicid, new_skill, perc, score, combo;
    std::int32_t perfect, great, good, ok, miss, fast, slow;
    std::uint16_t seq;
    std::int16_t meter_prog;
    std::int8_t rank;
    bool clear, fullcombo, excellent, is_new_meter, has_timing;
};

std::optional<Score> decode(const premium_history::Row& row);
}

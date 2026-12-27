#include "premium_stage.hpp"
#include <cstring>

namespace premium_stage {
namespace {
template<class T>
T field(const premium_history::Row& row, std::size_t offset) {
    T value;
    std::memcpy(&value, row.data() + offset, sizeof(value));
    return value;
}
}

std::optional<Score> decode(const premium_history::Row& row) {
    // Match the native gameend packer's difficulty, classic and bass mapping.
    constexpr std::uint16_t seq[][4] = {
        {0, 0, 0, 0}, {1, 5, 10, 12}, {2, 6, 11, 11},
        {3, 7, 10, 12}, {4, 8, 10, 12},
    };
    auto number = [&](std::size_t offset) { return field<std::int32_t>(row, offset); };
    const auto difficulty = field<std::uint32_t>(row, 220);
    if (!row[0] || difficulty >= std::size(seq) || number(232) < 0)
        return std::nullopt;
    const auto chart = number(740);
    const auto column = chart == 0 ? 2 : chart == 1 ? 3 : int(row[158] != 0);
    return Score{
        .date_ms = field<std::uint64_t>(row, 304),
        .meter = field<std::uint64_t>(row, 264),
        .musicid = number(232), .new_skill = number(324), .perc = number(176),
        .score = number(128), .combo = number(28),
        .perfect = number(8), .great = number(12), .good = number(16),
        .ok = number(20), .miss = number(24),
        .fast = number(36) + number(40) + number(44),
        .slow = number(60) + number(64) + number(68),
        .seq = seq[difficulty][column], .meter_prog = field<std::int16_t>(row, 272),
        .rank = field<std::int8_t>(row, 168), .clear = row[1] && !row[7],
        .fullcombo = row[157] != 0, .excellent = row[156] != 0,
        .is_new_meter = number(332) != 0, .has_timing = chart != 0xfe,
    };
}
}

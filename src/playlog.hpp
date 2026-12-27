#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace playlog {
using Byte                    = std::uint8_t;
constexpr unsigned grades     = 5;
constexpr int miss            = 4;
constexpr unsigned max_events = 65536;

struct Mark {
    unsigned tick, pulse;
    bool bar;
};

struct Chip {
    unsigned event, tick, pulse, hold;
    int lane, wail;
    unsigned sound_id{}, sound_ticks{}, volume{};
};

struct Progress {
    int score{}, combo{}, points{};
};

struct Frame {
    int tick{}, frets{-1}, pick{-1}, pads{-1}; // -1: no evidence; 0 is a real state
    int speed{}, line{}, pf_clock{-1};
    Progress progress{};
};

struct Meter {
    std::uint64_t good{};
    int progress{-1};
};

struct Display {
    std::array<char, 32> name{};
    std::array<char, 93> title{};
    int skill{-1}, previous_rate{-1}, pf_mode{}, play_clock{-1};
    bool registered{};
    Meter previous{};
};

struct Result {
    int score{}, max_combo{}, rank{}, percent{};
    bool clear{}, full_combo{}, excellent{};
    Meter current{};
    int achievement_record{-1}, phrase_record{-1}, clock{-1}, skill{-1};
    bool from_ui{};
};

struct PendingResult {
    std::wstring path;
    std::string text;
    Result result{};
};

struct Hit {
    int event, frame;
    unsigned tick, pulse, hold;
    int lane, grade;
    float native_delta; // target minus input, in 1/300 s. NaN = no timing evidence.
    bool wail;
    int frame_index{-1}, candidate{-1};
    Progress progress{};
};

struct Take {
    int player{}, part{}, difficulty{}, music_id{-1};
    unsigned build{}, skipped{};
    int random_mode{-1}; // Applied RANDOM setting for this seat. -1 for DM or unavailable.
    bool automatic{}, auto_patch_present{};
    std::array<int, 64> options{};
    unsigned option_count{}, chart_end{}, frames_dropped{};
    std::vector<Chip> chart;
    std::vector<Frame> frames;
    Result result{};
    Display display{};
    std::vector<Mark> grid;
    std::vector<Hit> hits;
    std::array<int, grades> native_counts{};
};

std::string serialize(const Take& take, const std::string& timestamp, bool complete);
void save(const Take& take, bool complete, PendingResult* pending = nullptr);
void finalize(const PendingResult& pending, const Result& result);
void catalog(std::string_view xml) noexcept;
void install();
} // namespace playlog

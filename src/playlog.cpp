#include "playlog.hpp"

#include <windows.h>

#include <cmath>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <filesystem>
#include <initializer_list>
#include <fstream>
#include <map>
#include <stdexcept>

#include "3rd_party/rapidxml.hpp"

#include "fmt/compile.h"
#include "log.hpp"

namespace playlog {
namespace {
struct Song {
    std::string title, raw;
    int sequence;
};
std::map<int, Song> songs;
constexpr const char* names[]  = {"PERFECT", "GREAT", "GOOD", "OK", "MISS"};
constexpr const char* parts[]  = {"Drums", "Guitar", "Bass"};
constexpr const char* random_names[] = {"OFF", "RANDOM", "S-RANDOM", "RANDOM+", "S-RANDOM+",
    "HYPER RANDOM", "HYPER S-RANDOM", "HYPER RANDOM+", "HYPER S-RANDOM+"};
constexpr const char* levels[] = {"NOV", "BSC", "ADV", "EXT", "MAS"};

const char* pick_name(int pick) {
    static constexpr const char* names[] = {"NONE", "UP", "DOWN", "BOTH", "UNSPECIFIED"};
    return unsigned(pick) < std::size(names) ? names[pick] : "UNAVAILABLE";
}

std::string identity(int part, int lane) {
    constexpr const char* pads[] = {"HH", "SN", "BD", "HT", "LT", "RC", "LC", "FT", "LP"};
    if (!part) return unsigned(lane) < std::size(pads) ? pads[lane] : "UNKNOWN";
    if (unsigned(lane) > 31) return "UNKNOWN";
    if (!lane) return "OPEN";
    std::string result;
    for (int i = 0; i < 5; ++i) {
        if (!(lane & (1 << i))) continue;
        if (!result.empty()) result += '+';
        result += "RGBYP"[i];
    }
    return result;
}

const Chip* find_chip(const Take& take, int event) {
    if (event < 0) return nullptr;
    auto it = std::lower_bound(take.chart.begin(), take.chart.end(), unsigned(event),
        [](const Chip& c, unsigned e) { return c.event < e; });
    return it != take.chart.end() && it->event == unsigned(event) ? &*it : nullptr;
}

// An observed controller frame is not a physical input timestamp. In particular,
// the timeout callback can occur many frames after the note crossed the line.
struct Diagnosis {
    const char* reason{"UNRESOLVED"};
    int frame{-1};
};

struct Evidence {
    const Take& take;
    bool ordered;
    std::vector<bool> used;
    explicit Evidence(const Take& t) : take(t), ordered(std::is_sorted(t.frames.begin(), t.frames.end(),
        [](const Frame& a, const Frame& b) { return a.tick < b.tick; })), used(t.frames.size()) {
        for (const auto& h : t.hits)
            if (h.grade != miss && unsigned(h.frame_index) < used.size()) used[h.frame_index] = true;
    }
    int at_line(int tick) const {
        if (!ordered) return -1;
        auto it = std::upper_bound(take.frames.begin(), take.frames.end(), tick,
            [](int t, const Frame& f) { return t < f.tick; });
        if (it == take.frames.begin() || tick - std::int64_t((it - 1)->tick) > 15) return -1;
        return int(it - take.frames.begin()) - 1;
    }
    Diagnosis pick_at(int i, const Chip* chip) const {
        if (unsigned(i) >= used.size() || used[i]) return {};
        const auto& f = take.frames[i];
        if (f.pick <= 0 || f.frets < 0) return {};
        if (!chip) return {f.frets ? "EXTRA_PICK" : "PICK_WITHOUT_FRETS", i};
        if (chip->lane == f.frets) return {"PICK_MATCHED_FRETS", i};
        return {f.frets == 0 ? "PICK_WITHOUT_FRETS" : "WRONG_FRETS_PICK", i};
    }
    Diagnosis miss_at(const Hit& h) const {
        if (!take.part) return {"DRUM_MISS"};
        if (take.automatic || h.frame_index < 0) return {};
        if (h.event < 0) return pick_at(h.frame_index, find_chip(take, h.candidate));
        const auto* chip = find_chip(take, h.event);
        if (!chip || !ordered || chip->tick > 300u * 86400) return {};
        const int t = int(chip->tick), line = at_line(t);
        if (line < 0 || take.frames[line].frets < 0) return {};
        // Limit the observation to this note's half of each inter-note gap.
        // Never reassign a successful neighbour's pick or invent a late input.
        int lo = t - 59, hi = t + 59;
        if (chip != take.chart.data()) {
            const auto prev = (chip - 1)->tick;
            if (prev >= chip->tick) return {};
            lo = std::max(lo, (t + int(prev)) / 2 + 1);
        }
        if (chip != &take.chart.back()) {
            const auto next = (chip + 1)->tick;
            if (next <= chip->tick) return {};
            hi = std::min(hi, int((chip->tick + next - 1) / 2));
        }
        auto it = std::lower_bound(take.frames.begin(), take.frames.end(), lo,
            [](const Frame& f, int value) { return f.tick < value; });
        int last = lo, pick = -1;
        bool gap = false, other = false, pressed = false;
        for (; it != take.frames.end() && it->tick <= hi; ++it) {
            const int i = int(it - take.frames.begin());
            if (it->tick - last > 15 || it->frets < 0 || it->pick < 0) gap = true;
            last = it->tick;
            pressed |= it->frets > 0;
            if (it->pick <= 0) continue;
            if (used[i]) { other = true; continue; }
            if (pick >= 0) return {};
            pick = i;
        }
        if (gap || hi - last > 15 || other) return {};
        if (pick >= 0) return pick_at(pick, chip);
        if (take.frames[line].frets) return {"FRETS_WITHOUT_PICK", line};
        if (pressed) return {};
        return {chip->lane ? "NO_INPUT" : "OPEN_WITHOUT_PICK", line};
    }
};

std::string number_or_null(int value) { return value < 0 ? "null" : std::to_string(value); }

// Display buffers are CP932, not UTF-8 and not the machine's system locale.
// Never read past a slot or fall back to a hidden account name.
template<size_t N>
std::string display_string(const std::array<char, N>& bytes) {
    auto end = std::find(bytes.begin(), bytes.end(), '\0');
    if (end == bytes.end() || end == bytes.begin()) return "null";
    std::array<wchar_t, N> wide{};
    const int count = MultiByteToWideChar(932, MB_ERR_INVALID_CHARS, bytes.data(),
        int(end - bytes.begin()), wide.data(), int(N));
    if (count <= 0) return "null";
    std::array<char, 4 * N> utf8{};
    const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), count,
        utf8.data(), int(utf8.size()), nullptr, nullptr);
    if (length <= 0) return "null";
    std::string out = "\"";
    for (int i = 0; i < length; ++i) {
        unsigned char ch = utf8[i];
        if (ch < 32 || ch == 127) return "null";
        if (ch == '"' || ch == '\\') out += '\\';
        out += char(ch);
    }
    return out + '"';
}

const char* boolean_or_null(int value) {
    return value < 0 ? "null" : value ? "true" : "false";
}

std::string meter_string(Meter meter) {
    // 64-bit bit fields cannot be represented losslessly by JSON/JS numbers.
    return meter.progress < 0 ? "null" : fmt::format("\"{}\"", meter.good);
}

std::string result_json(const Result& r) {
    return fmt::format("{{\"score\":{},\"max_combo\":{},\"rank_raw\":{},\"achievement_raw\":{},"
        "\"clear\":{},\"full_combo\":{},\"excellent\":{},\"meter\":{},\"meter_prog\":{},"
        "\"achievement_new_record\":{},\"phrase_new_record\":{},\"record_source\":\"{}\","
        "\"result_clock_60hz\":{},\"profile_skill_x100\":{}}}",
        r.score, r.max_combo, r.rank, r.percent, r.clear, r.full_combo, r.excellent,
        meter_string(r.current), number_or_null(r.current.progress),
        boolean_or_null(r.achievement_record), boolean_or_null(r.phrase_record),
        r.from_ui ? "result_ui" : "settlement", number_or_null(r.clock), number_or_null(r.skill));
}

// The frame stream contains most of the integers in a take. Append their
// decimal digits directly to the output buffer instead of creating temporary
// strings and parsing a format string for every controller poll.
void append_int(fmt::memory_buffer& bytes, int value) {
    const fmt::format_int digits(value);
    bytes.append(digits.data(), digits.data() + digits.size());
}

void append_optional(fmt::memory_buffer& bytes, int value) {
    if (value < 0) bytes.append(std::string_view("null"));
    else append_int(bytes, value);
}

void write_display(fmt::memory_buffer& bytes, const Take& take) {
    auto out = fmt::appender(bytes);
    const auto& view = take.display;
    fmt::format_to(out, "\"player_name\":{},\"player_title\":{},\"profile_skill_x100\":{},"
        "\"pf_mode\":{},\"play_clock_60hz\":{},\"pf_clock_60hz\":", display_string(view.name),
        display_string(view.title), number_or_null(view.skill), view.pf_mode, number_or_null(view.play_clock));
    if (view.pf_mode) {
        fmt::format_to(out, "[");
        for (size_t i = 0; i < take.frames.size(); ++i) {
            if (i) bytes.push_back(',');
            append_optional(bytes, take.frames[i].pf_clock);
        }
        fmt::format_to(out, "]");
    } else fmt::format_to(out, "null");
    fmt::format_to(out, ",\n\"history\":");
    if (!view.registered) {
        fmt::format_to(out, "null,\n");
        return;
    }
    fmt::format_to(out, "{{\"before_achievement_raw\":{},\"before_meter\":{},\"before_meter_prog\":{},"
        "\"best_phrase\":", number_or_null(view.previous_rate), meter_string(view.previous),
        number_or_null(view.previous.progress));
    if (view.previous.progress <= 0) {
        fmt::format_to(out, "null");
    } else {
        fmt::format_to(out, "[");
        for (int i = 0; i < 64; ++i)
            fmt::format_to(out, "{}{}", i ? "," : "", i > view.previous.progress ? "null" :
                boolean_or_null(int((view.previous.good >> i) & 1)));
        fmt::format_to(out, "]");
    }
    fmt::format_to(out, "}},\n");
}

void write_replay(fmt::memory_buffer& bytes, const Take& take, const Evidence& evidence, bool complete) {
    auto out = fmt::appender(bytes);
    const bool delta = take.build == 2025122301;
    fmt::format_to(out, "\"replay\":{{\"source\":\"runtime_sq3\",\"chart_end_tick\":{},"
        "\"frames_dropped\":{},\"clock_ordered\":{},\n", take.chart_end, take.frames_dropped, evidence.ordered);
    write_display(bytes, take);
    fmt::format_to(out, "\"sections\":[{{\"kind\":\"loading\",\"until\":\"asset_play_start\"}},"
        "{{\"kind\":\"play\",\"until\":\"last_frame\"}}");
    if (complete) fmt::format_to(out, ",{{\"kind\":\"result\",\"until\":\"asset_animation_end\"}}");
    fmt::format_to(out, "],\n\"settings\":");
    if (!take.option_count) {
        fmt::format_to(out, "null");
    } else {
        const auto& o = take.options;
        // Native integers, not physical pixels or speed multipliers. See the
        // per-version playstyle tables in the recorder format documentation.
        fmt::format_to(out, "{{\"speed_raw\":{},\"judge_line_raw\":{},\"reverse_raw\":{},"
            "\"left_handed_raw\":{},\"risky_raw\":{},\"button_count_raw\":{},"
            "\"timing_raw\":{},\"shutter_in_raw\":{},\"shutter_out_raw\":{},\"playstyle\":[",
            o[delta ? 4 : 1], o[delta ? 21 : 6], o[delta ? 9 : 7], o[delta ? 8 : 12],
            o[delta ? 7 : 16], o[delta ? 13 : 14], o[delta ? 18 : 36], o[delta ? 27 : 4], o[delta ? 28 : 5]);
        for (unsigned i = 0; i < take.option_count; ++i) fmt::format_to(out, "{}{}", i ? "," : "", o[i]);
        fmt::format_to(out, "]}}");
    }
    fmt::format_to(out, ",\n\"chips\":[");
    bool comma = false;
    for (const auto& e : take.chart) {
        const int line = e.tick <= 300u * 86400 ? evidence.at_line(int(e.tick)) : -1;
        fmt::format_to(out, FMT_COMPILE("{}{{\"event\":{},\"tick\":{},\"pulse\":{},\"lane\":{},\"identity\":\"{}\","
            "\"hold_ticks\":{},\"wail\":{},\"line_frame\":{},\"sound_id\":{},\"sound_ticks\":{},\"volume\":{}}}"),
            comma ? ",\n" : "", e.event, e.tick, e.pulse, e.lane, identity(take.part, e.lane),
            e.hold, e.wail, number_or_null(line), e.sound_id, e.sound_ticks, e.volume);
        comma = true;
    }
    fmt::format_to(out, "],\n\"frame_fields\":[\"tick\",\"frets\",\"pick\",\"pads\",\"score\",\"combo\","
        "\"points\",\"speed_raw\",\"judge_line_raw\"],\n\"frames\":[");
    for (size_t i = 0; i < take.frames.size(); ++i) {
        const auto& f = take.frames[i];
        bytes.append(std::string_view(i ? ",\n[" : "["));
        append_int(bytes, f.tick);
        bytes.push_back(',');
        append_optional(bytes, f.frets);
        bytes.append(std::string_view(",\""));
        bytes.append(std::string_view(pick_name(f.pick)));
        bytes.append(std::string_view("\","));
        append_optional(bytes, f.pads);
        for (int value : {f.progress.score, f.progress.combo, f.progress.points}) {
            bytes.push_back(',');
            append_int(bytes, value);
        }
        if (take.option_count) {
            // Negative judge-line offsets are valid, not missing values.
            bytes.push_back(',');
            append_int(bytes, f.speed);
            bytes.push_back(',');
            append_int(bytes, f.line);
        } else bytes.append(std::string_view(",null,null"));
        bytes.push_back(']');
    }
    fmt::format_to(out, "],\n\"result\":");
    fmt::format_to(out, "{}", complete ? result_json(take.result) : "null");
    fmt::format_to(out, "}},\n");
}

std::wstring filename_title(int id) {
    const auto it = songs.find(id);
    if (it == songs.end() || it->second.raw.empty()) return L"Unknown";
    const auto& title = it->second.raw;
    int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, title.data(), int(title.size()), nullptr, 0);
    if (!size) return L"Unknown";
    std::wstring result(size, L' ');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, title.data(), int(title.size()), result.data(), size);
    for (auto& c : result)
        if (c < 32 || std::wstring_view(L"<>:\"/\\|?*").find(c) != std::wstring_view::npos) c = L'_';
    if (result.size() > 72) result.resize(72);
    if (!result.empty() && IS_HIGH_SURROGATE(result.back())) result.pop_back();
    while (!result.empty() && (result.back() == L'.' || result.back() == L' ')) result.pop_back();
    return result.empty() ? L"Unknown" : result;
}
} // namespace

// Use the merged catalog (including custom songs), never a player profile.
// Cache escaped titles at startup so the judgement path does no XML or file I/O.
void catalog(std::string_view xml) noexcept {
    try {
        std::string buffer(xml);
        rapidxml::xml_document<> doc;
        doc.parse<rapidxml::parse_no_data_nodes>(buffer.data());
        auto* root = doc.first_node("mdb");
        if (!root)
            return;
        for (auto* row = root->first_node("mdb_data"); row; row = row->next_sibling("mdb_data")) {
            auto* key   = row->first_node("music_id");
            auto* value = row->first_node("title_name");
            int id{};
            if (!key || !value ||
                std::from_chars(key->value(), key->value() + key->value_size(), id).ec !=
                    std::errc{})
                continue;
            std::string escaped;
            for (unsigned char ch : std::string_view(value->value(), value->value_size())) {
                if (ch == '"' || ch == '\\')
                    escaped += '\\';
                escaped += ch < 32 ? ' ' : ch;
            }
            // Shared charts can be filed under a different number from the song.
            int sequence = -1;
            if (auto* field = row->first_node("seq_id")) {
                const auto* end = field->value() + field->value_size();
                const auto result = std::from_chars(field->value(), end, sequence);
                if (result.ec != std::errc{} || result.ptr != end)
                    sequence = -1;
            }
            songs[id] = {std::move(escaped), std::string(value->value(), value->value_size()), sequence};
        }
    } catch (...) {
    } // An unavailable title must not disable logging or customs.
}

namespace {
void encode(fmt::memory_buffer& bytes, const Take& take, const std::string& timestamp, bool complete) {
    // Approximate bytes per row. Longer recordings can still grow the buffer.
    bytes.reserve(2048 + take.frames.size() * 52 + take.chart.size() * 160 +
                  take.hits.size() * 336 + take.grid.size() * 20);
    auto out = fmt::appender(bytes);
    fmt::format_to(out,
        "{{\n\"format\":\"gitadorahax.playlog.v2\",\"time_utc\":\"{}\",\"build\":{},"
        "\"music_id\":{},\"player\":{},\"part\":\"{}\",\"difficulty\":\"{}\",\n"
        "\"ticks_per_second\":300,\"complete\":{},\"auto_hint\":{},\"dropped\":{},\n",
        timestamp, take.build, take.music_id, take.player + 1, parts[take.part],
        levels[take.difficulty], complete, take.automatic, take.skipped);
    fmt::format_to(out, "\"auto_patch_present\":{},", take.auto_patch_present);
    if (take.part != 0 && unsigned(take.random_mode) < std::size(random_names)) {
        const bool fuzz_hyper = take.build == 2024022000 && take.random_mode == 3;
        fmt::format_to(out, "\"random_mode\":{},\"random_name\":\"{}\",\n", take.random_mode,
            fuzz_hyper ? "HYPER RANDOM" : random_names[take.random_mode]);
    } else {
        fmt::format_to(out, "\"random_mode\":null,\"random_name\":null,\n");
    }
    const Evidence evidence(take);
    write_replay(bytes, take, evidence, complete);
    const auto it = songs.find(take.music_id);
    if (it != songs.end()) {
        fmt::format_to(out, "\"title\":\"{}\",\n", it->second.title);
        if (it->second.sequence >= 0)
            fmt::format_to(out, "\"seq_id\":{},\n", it->second.sequence);
    }
    fmt::format_to(out, "\"native_counts\":{{");
    for (unsigned i = 0; i < grades; ++i)
        fmt::format_to(out, "{}\"{}\":{}", i ? "," : "", names[i], take.native_counts[i]);
    fmt::format_to(out, "}},\n\"grid\":[");
    bool comma = false;
    for (const auto& m : take.grid) {
        fmt::format_to(out, FMT_COMPILE("{}[{},{},{}]"), comma ? "," : "", m.tick, m.pulse, int(m.bar));
        comma = true;
    }
    fmt::format_to(out, "],\n\"notes\":[\n");
    comma = false;
    std::array<unsigned, grades> counts{};
    for (const auto& h : take.hits) {
        const bool linked     = h.event >= 0;
        const bool measured   = linked && h.grade != miss && std::isfinite(h.native_delta);
        const char* direction = !measured            ? (h.grade == miss ? "MISS" : "UNKNOWN")
                                : h.native_delta > 0 ? "FAST"
                                : h.native_delta < 0 ? "SLOW"
                                                     : "EXACT";
        fmt::format_to(out, FMT_COMPILE("{}{{\"frame_tick\":{},\"judgement\":\"{}\",\"timing\":\"{}\","),
            comma ? ",\n" : "", h.frame, names[h.grade], direction);
        if (linked)
            fmt::format_to(out,
                FMT_COMPILE("\"event\":{},\"tick\":{},\"pulse\":{},\"lane\":{},\"hold_ticks\":{},\"wail\":{},"),
                h.event, h.tick, h.pulse, h.lane, h.hold, h.wail);
        else
            fmt::format_to(out, "\"event\":null,\"tick\":null,\"pulse\":null,\"lane\":null,");
        ++counts[h.grade];
        const auto* frame = unsigned(h.frame_index) < take.frames.size() ? &take.frames[h.frame_index] : nullptr;
        fmt::format_to(out, FMT_COMPILE("\"identity\":{},\"frame_index\":{},\"frets\":{},\"pick\":\"{}\",\"score\":{},"
            "\"combo\":{},\"points\":{},\"counts\":[{},{},{},{},{}],"),
            linked ? "\"" + identity(take.part, h.lane) + "\"" : "null", number_or_null(h.frame_index),
            number_or_null(frame ? frame->frets : -1), pick_name(frame ? frame->pick : -1),
            h.progress.score, h.progress.combo, h.progress.points,
            counts[0], counts[1], counts[2], counts[3], counts[4]);
        if (h.grade == miss) {
            const auto m = evidence.miss_at(h);
            fmt::format_to(out, "\"miss_reason\":\"{}\",\"evidence_frame\":{},\"candidate_event\":{},",
                m.reason, number_or_null(m.frame), number_or_null(h.candidate));
        }
        if (measured)
            fmt::format_to(out, "\"offset_ticks\":{},\"offset_ms\":{:.4f}}}",
                h.native_delta == 0 ? 0.0f : -h.native_delta,
                h.native_delta == 0 ? 0.0 : h.native_delta * (-1000.0 / 300.0));
        else
            fmt::format_to(out, "\"offset_ticks\":null,\"offset_ms\":null}}");
        comma = true;
    }
    fmt::format_to(out, "\n]}}\n");
}

// The result screen only changes a small JSON object. Stream the unchanged
// prefix and suffix into the temporary file without copying the whole take.
void publish(const std::filesystem::path& path, std::initializer_list<std::string_view> chunks, bool replace) {
    namespace fs = std::filesystem;
    const fs::path tmp = path.wstring() + L".tmp";
    HANDLE file        = CreateFileW(
        tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        throw std::runtime_error("cannot create playlog");
    bool ok = true;
    for (const auto chunk : chunks) {
        DWORD written{};
        if (chunk.size() > MAXDWORD ||
            !WriteFile(file, chunk.data(), static_cast<DWORD>(chunk.size()), &written, nullptr) ||
            written != chunk.size()) {
            ok = false;
            break;
        }
    }
    CloseHandle(file);
    if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0))) {
        DeleteFileW(tmp.c_str());
        throw std::runtime_error("cannot finish playlog");
    }
}
} // namespace

std::string serialize(const Take& take, const std::string& timestamp, bool complete) {
    fmt::memory_buffer bytes;
    encode(bytes, take, timestamp, complete);
    return fmt::to_string(bytes);
}

// DELTA initializes both NEW indicators later than scoring. Replace only our
// own unmodified early snapshot; a missing/skipped UI must never lose a take.
void finalize(const PendingResult& pending, const Result& result) {
    const std::filesystem::path path(pending.path);
    const auto previous = result_json(pending.result);
    const auto pos = pending.text.find(previous);
    if (pos == std::string::npos || std::filesystem::file_size(path) != pending.text.size()) return;
    const std::string_view snapshot = pending.text;
    std::ifstream file(path, std::ios::binary);
    std::array<char, 32768> block;
    for (size_t i = 0; i < snapshot.size(); i += block.size()) {
        const auto chunk = snapshot.substr(i, block.size());
        if (!file.read(block.data(), chunk.size()) ||
            std::string_view(block.data(), chunk.size()) != chunk) return;
    }
    if (file.peek() != std::char_traits<char>::eof() || file.bad()) return;
    file.close();
    const auto updated = result_json(result);
    publish(path, {snapshot.substr(0, pos), updated, snapshot.substr(pos + previous.size())}, true);
}

void save(const Take& take, bool complete, PendingResult* pending) {
    namespace fs = std::filesystem;
    static std::atomic_uint serial{};
    SYSTEMTIME t{};
    GetSystemTime(&t);
    auto time = fmt::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z", t.wYear, t.wMonth, t.wDay,
        t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    fmt::memory_buffer bytes;
    encode(bytes, take, time, complete);
    std::erase(time, ':');
    const fs::path directory = "playlog";
    fs::create_directory(directory);
    const auto prefix = fmt::format("{}_{:04}_", time, take.music_id);
    const auto suffix = fmt::format("_{}_{}_P{}_{}_{}.json", parts[take.part], levels[take.difficulty],
        take.player + 1, GetCurrentProcessId(), ++serial);
    const auto path = directory / (std::wstring(prefix.begin(), prefix.end()) + filename_title(take.music_id) +
                                     std::wstring(suffix.begin(), suffix.end()));
    const auto full = fs::absolute(path);
    publish(full, {std::string_view(bytes.data(), bytes.size())}, false);
    if (pending) *pending = {full.wstring(), fmt::to_string(bytes), take.result};
    std::array<int, grades> observed{};
    unsigned linked = 0;
    for (const auto& hit : take.hits) {
        ++observed[hit.grade];
        linked += hit.event >= 0;
    }
    const auto utf8 = path.generic_u8string();
    log_info("Playlog: {} judgements, {} linked to chart, saved to {}", take.hits.size(), linked,
        std::string_view(reinterpret_cast<const char*>(utf8.data()), utf8.size()));
    if (complete && (observed != take.native_counts || take.skipped))
        log_warning("Playlog: P{} event counts differ from the native result; check the report",
            take.player + 1);
}
} // namespace playlog

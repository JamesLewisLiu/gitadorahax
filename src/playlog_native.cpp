#include <windows.h>

#include <cmath>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <limits>
#include <span>

#include "3rd_party/MinHook.h"
#include "3rd_party/md5.h"

#include "log.hpp"
#include "playlog.hpp"

namespace playlog {
namespace {
struct Code {
    unsigned rva, length;
};
struct Profile {
    unsigned stamp, size, date;
    unsigned context, active, instrument, seeker, rows, stride, row_size, music, timing, automatic;
    // Applied per-seat playstyle, not the shared, transient menu cursor.
    unsigned random_field, player_stride;
    Code pass, score, finish, alternate;
    const char* digest;
};
constexpr Profile profiles[] = {
    {0x69435e80, 0x35b68000, 2025122301, 0x7d73c8, 0x34bc6055, 0x34bc60ac, 0x3049c258, 0x34bc6620,
        283384, 832, 232, 4160, 180, 0x29321a0 + 20, 2322584,
        {0x275190, 0x166c}, {0x272cc0, 0x58d}, {0x276970, 0x73d},
        {0x277100, 0x16ad}, "ca7dbee5c2c47471b49cfa8b2ad1b163"},
    {0x67fc856a, 0x2695000, 2025042300, 0x1f5568, 0x25a281d, 0x25a2874, 0x414a58, 0x25a2de0, 282664,
        800, 244, 4180, 200, 0xf3c448 + 40, 2292240,
        {0x95a10, 0x17e0}, {0x980a0, 0x419}, {0x95200, 0x71f},
        {0x93d70, 0x148c}, "b7727b5deaebe3f4a63495cc493973a3"},
    {0x67a4777e, 0x2692000, 2025021201, 0x1f2568, 0x259f7ad, 0x259f804, 0x4119e8, 0x259fd70, 282664,
        800, 244, 4180, 200, 0xf393d8 + 40, 2292240,
        {0x95b40, 0x17e0}, {0x981d0, 0x419}, {0x95330, 0x71f},
        {0x93ea0, 0x148c}, "f371232ca35988ffacdeee9e32e16542"},
    {0x65c44dda, 0x2719000, 2024022000, 0x1da568, 0x262b95d, 0x262b9b4, 0x5f70f8, 0x262bf20, 281192,
        736, 196, 4164, 184, 0xfa729c + 40, 2888488,
        {0x9d290, 0x164c}, {0x9f7c0, 0x413}, {0x9ca50, 0x71f},
        {0x9b530, 0x1516}, "ff6670db1a120d2bb1916f7ed4469418"},
};
constexpr Code async_drum{0x1febd0, 0x1dc};
constexpr Code delta_timing[] = {
    {0x274430, 0xa7}, {0x2744e0, 0x493}, {0x274980, 0x206}, {0x274b90, 0x5f4}};
constexpr float unknown = std::numeric_limits<float>::quiet_NaN();
const Profile* profile;
bool auto_patch;
Byte* image;
using I64 = std::int64_t;
int (*delta_pass)(int, I64, char, unsigned);
I64 (*legacy_pass)(int, int);
I64 (*delta_score)(unsigned, I64, I64, I64, char);
I64 (*legacy_score)(unsigned, int);
void (*drum_input)(unsigned, const Byte*, float, float, int, char);
void (*result)();
I64 (*alternate)();
I64 (*wave_alternate)(I64, I64, I64, I64);

template <typename T>
T read(const Byte* src, size_t offset = 0) {
    T value;
    std::memcpy(&value, src + offset, sizeof(value));
    return value;
}

bool readable(const Byte* src, size_t size, bool module = false) {
    MEMORY_BASIC_INFORMATION page{};
    while (size) {
        if (!src || !VirtualQuery(src, &page, sizeof(page)) || page.State != MEM_COMMIT ||
            (page.Protect & (PAGE_GUARD | PAGE_NOACCESS)) ||
            (module && (page.AllocationBase != image || page.Type != MEM_IMAGE)))
            return false;
        const auto n =
            std::min(size, page.RegionSize - (src - static_cast<Byte*>(page.BaseAddress)));
        if (!n)
            return false;
        src += n;
        size -= n;
    }
    return true;
}

// The runtime SQ3T header is followed by 64-byte events. The beat map is
// seeker 0, DM is 1 and the two string seats are 2 and 3 respectively.
constexpr unsigned queue_size = 2048, seeker_size = 0x4020;
unsigned chart_size(const Byte* chart, bool grid) {
    if (!readable(chart, 32) || read<unsigned>(chart, 12) != 32 ||
        read<unsigned>(chart, 28) != 64 || read<std::uint16_t>(chart, 24) != 300 ||
        chart[21] != unsigned(grid))
        return 0;
    unsigned count = read<unsigned>(chart, 16);
    if (!count || count > max_events || !readable(chart, 32 + count * 64))
        return 0;
    return count;
}

struct Play {
    Take take;
    PendingResult pending;
    const Byte* chart{};
    const Byte* options{};
    unsigned events{};
    int slot{}, last_frame{};
    // Indexed by original SQ3T event number; non-playable entries have no chip.
    std::vector<int> chip_index;
};
Play plays[2];

// DELTA polls the two controllers into 20-byte snapshots. The TEST display
// gives RGBYP, UP, DOWN in bits 0..6; +12 carries the rising edges. Older
// builds expose the corresponding non-consuming getters from libsystem.
using InputGetter = int (*)(int);
struct InputSource {
    std::array<InputGetter, 8> guitar{};
    std::array<InputGetter, 9> drums{};
    bool delta_ready{};
    void init(bool delta) {
        if (delta) {
            delta_ready = readable(image + 0x304d50e8, 40, true);
            return;
        }
        auto system = GetModuleHandleW(L"libsystem.dll");
        if (!system) return;
        auto getter = [system](const char* name) {
            return reinterpret_cast<InputGetter>(GetProcAddress(system, name));
        };
        guitar = {getter("?sys_input_neck1@@YAHH@Z"), getter("?sys_input_neck2@@YAHH@Z"),
            getter("?sys_input_neck3@@YAHH@Z"), getter("?sys_input_neck4@@YAHH@Z"),
            getter("?sys_input_neck5@@YAHH@Z"), getter("?sys_input_pick_up_on@@YAHH@Z"),
            getter("?sys_input_pick_down_on@@YAHH@Z"), getter("?sys_input_pick_on@@YAHH@Z")};
        drums = {getter("?sys_input_hi_hat_on@@YAHH@Z"), getter("?sys_input_snare_on@@YAHH@Z"),
            getter("?sys_input_bass_drum_on@@YAHH@Z"), getter("?sys_input_high_tom_on@@YAHH@Z"),
            getter("?sys_input_low_tom_on@@YAHH@Z"), getter("?sys_input_cymbal_on@@YAHH@Z"),
            getter("?sys_input_cymbal_left_on@@YAHH@Z"), getter("?sys_input_floor_tom_on@@YAHH@Z"),
            getter("?sys_input_hi_hat_pedal_on@@YAHH@Z")};
    }
    void poll(Frame& f, int seat, bool dm) const {
        if (delta_ready) {
            const auto* state = image + 0x304d50e8 + 20 * seat;
            const unsigned edge = read<unsigned>(state, 12);
            if (dm) {
                f.pads = int(edge & 0x1ff);
            } else {
                f.frets = int(read<unsigned>(state) & 31);
                f.pick = int((edge >> 5) & 3);
                if (!f.pick && (edge & 128)) f.pick = 4;
            }
        } else if (dm) {
            int mask = 0;
            for (unsigned lane = 0; lane < drums.size(); ++lane) {
                if (!drums[lane]) return;
                if (drums[lane](seat)) mask |= 1 << lane;
            }
            f.pads = mask;
        } else {
            if (std::find(guitar.begin(), guitar.end(), nullptr) != guitar.end()) return;
            f.frets = 0;
            for (unsigned i = 0; i < 5; ++i)
                if (guitar[i](seat)) f.frets |= 1 << i;
            f.pick = int(guitar[5](seat) != 0) | (int(guitar[6](seat) != 0) << 1);
            if (!f.pick && guitar[7](seat)) f.pick = 4;
        }
    }
} inputs;

const Byte* stage(const Play& play) {
    return image + profile->rows + play.take.player * profile->stride + play.slot * profile->row_size;
}

unsigned final_score_field() {
    return profile->date == 2025122301 ? 128 : profile->date == 2024022000 ? 84 : 132;
}

Progress progress(const Play& play) {
    const auto* row = stage(play);
    const bool delta = profile->date == 2025122301;
    const bool fuzz = profile->date == 2024022000;
    return {read<int>(row, final_score_field() - 4), read<int>(row, delta ? 216 : fuzz ? 176 : 224),
        read<int>(row, delta ? 136 : fuzz ? 96 : 144)};
}

void snapshot_settings(Play& play) {
    const bool delta = profile->date == 2025122301;
    const auto offset = profile->random_field - (delta ? 20 : 40) + play.take.player * profile->player_stride;
    const auto count = delta ? 64u : profile->date == 2024022000 ? 51u : 53u;
    auto& take = play.take;
    play.options = nullptr;
    take.option_count = 0;
    take.random_mode = -1;
    if (!readable(image + offset, count * sizeof(int), true)) return;
    play.options = image + offset;
    std::memcpy(take.options.data(), play.options, count * sizeof(int));
    take.option_count = count;
    const unsigned mode = take.options[delta ? 5 : 10];
    if (take.part && mode <= (profile->date == 2024022000 ? 3u : 8u)) take.random_mode = int(mode);
}

void snapshot_sequence(Play& play) {
    auto& take = play.take;
    // Allocate once at install, initialize only the current SQ3T range.
    play.chip_index.assign(play.events, -1);
    take.chart_end = 0;
    for (unsigned i = 0; i < play.events; ++i) {
        const auto* e = play.chart + 32 + 64 * i;
        const auto tick = read<unsigned>(e);
        take.chart_end = std::max(take.chart_end, tick);
        if (read<unsigned>(e, 4) != 16 || (e[52] & 1)) continue;
        const unsigned hold = take.part ? read<unsigned>(e, 8) : 0;
        const int wail = take.part && (e[50] & 1) ? (e[49] == 2 ? -1 : 1) : 0;
        play.chip_index[i] = int(take.chart.size());
        take.chart.push_back({i, tick, read<unsigned>(e, 16), hold, e[48], wail,
            read<unsigned>(e, 32), read<unsigned>(e, 36), e[45]});
        take.chart_end = std::max(take.chart_end, tick + std::max(hold, 1u));
    }
}


// Per-build offsets into the active game context (not profile / card data).
// Meter cursors and achievement are DWORD indices. Strings are the two
// display slots copied for the HUD and result, including native name masking.
struct ContextLayout {
    unsigned active, has_profile, name, title, skill, pf_mode;
    unsigned previous_rate, current_meter, history_meter, options_ptr, improvement;
};
constexpr ContextLayout delta_context{138,249,253,317,512,0x2927bb0,1109,1184,1314,552,328};
constexpr ContextLayout april_context{149,269,273,337,532,0xf3215c,1127,1204,1334,568,344};
constexpr ContextLayout feb_context{149,269,273,337,532,0xf2f0ec,1127,1204,1334,568,344};
constexpr ContextLayout fuzz_context{133,253,257,321,516,0xf9cd6c,1121,1198,1328,520,296};
const ContextLayout& layout(const Profile& p) {
    switch (p.date) {
        case 2025122301: return delta_context;
        case 2025042300: return april_context;
        case 2025021201: return feb_context;
        default: return fuzz_context;
    }
}

int pf_clock(int mode) {
    const auto* clock = image + layout(*profile).pf_mode;
    if ((mode != 1 && mode != 2) || read<int>(clock) != mode) return -1;
    return read<int>(clock, 4);
}

// Native before_meter uses bit i=1 for an unbroken bin. Progress 64 means
// the entire track; for partial takes the engine includes the cursor bin.
Meter meter_at(const Byte* context, unsigned first, unsigned seat, bool cleared = false) {
    Meter value;
    const int cursor = cleared ? 64 : read<int>(context, 4 * (first + 128 + seat));
    if (cursor < 0 || cursor > 64) return value;
    value.progress = cursor;
    if (!cursor) return value;
    for (int i = 0; i < 64 && i <= cursor; ++i) {
        if (read<int>(context, 4 * (first + 64 * seat + i)) == 0)
            value.good |= std::uint64_t{1} << i;
    }
    return value;
}

void snapshot_display(Take& take) {
    const auto& l = layout(*profile);
    const auto* ctx = read<const Byte*>(image, profile->context);
    const unsigned seat = take.player;
    auto& view = take.display;
    view = {};
    const int mode = read<int>(image, l.pf_mode);
    if (mode == 1 || mode == 2) {
        view.pf_mode = mode;
        view.play_clock = pf_clock(mode);
    }
    if (!readable(ctx, 4 * (l.history_meter + 130), true) || !ctx[l.active + seat]) return;
    // Copy bounded display strings now. Convert them only after the song.
    std::memcpy(view.name.data(), ctx + l.name + 32 * seat, view.name.size());
    if (!ctx[l.has_profile + seat]) return;
    view.registered = true;
    std::memcpy(view.title.data(), ctx + l.title + 93 * seat, view.title.size());
    const int skill = read<int>(ctx, l.skill + 12 * seat);
    if (skill >= 0 && skill <= 999999) view.skill = skill;
    const int rate = read<int>(ctx, 4 * (l.previous_rate + seat));
    if (rate >= 0 && rate <= 10000) view.previous_rate = rate;
    view.previous = meter_at(ctx, l.history_meter, seat);
}

// The two NEW labels are separate from gameend's combined is_new_meter.
// For the clear bar 39F5B0 first compares progress, then unbroken bins on
// equal progress. A failed first attempt with no previous bar gets no badge.
int improved_meter(Meter before, Meter current, bool clear) {
    if (before.progress < 0 || current.progress < 0) return -1;
    if (!current.progress || (!clear && !before.progress)) return 0;
    if (before.progress != current.progress) return current.progress > before.progress;
    return std::popcount(current.good) > std::popcount(before.good);
}

void snapshot_records(Take& take, const Byte* row) {
    const auto& l = layout(*profile);
    auto& outcome = take.result;
    outcome.clock = pf_clock(take.display.pf_mode);
    const auto* ctx = read<const Byte*>(image, profile->context);
    if (!readable(ctx, 4 * (l.history_meter + 130), true) || !ctx[l.active + take.player]) return;
    outcome.current = meter_at(ctx, l.current_meter, take.player, row[1] != 0);
    if (!take.display.registered || !ctx[l.has_profile + take.player] || !row[0]) return;
    outcome.achievement_record = row[1] && read<int>(row, l.improvement) > 0;
    const auto* options = read<const Byte*>(row, l.options_ptr);
    if (!options || !readable(options, 46 * sizeof(int))) return;
    // Use the applied stage options, not the menu cursor or a global auto patch.
    const auto option = [options](int index) { return read<int>(options, 4 * index); };
    bool excluded;
    if (profile->date == 2025122301) {
        const bool assisted = take.part ? option(12) == 1 || option(12) == 2 || option(13) != 0
                                        : option(12) != 0;
        excluded = option(45) == 2 && assisted;
    } else if (take.part) {
        excluded = option(15) == 1 || option(17) == 1 || option(17) == 2 ||
                   (read<int>(image, profile->instrument - 0x74) == 1 && option(14) != 0);
    } else {
        excluded = option(17) != 0;
    }
    outcome.phrase_record = excluded ? 0 : improved_meter(take.display.previous, outcome.current, row[1] != 0);
}

// Explicit DELTA option-preview and lesson IDs; gaps are playable songs.
constexpr std::array delta_preview_ids = {
    6010,
    6011,
    6012,
    6013,
};

bool preview_id(int id) {
    return profile->date == 2025122301 && std::ranges::contains(delta_preview_ids, id);
}

// Normal DELTA results arm these two independent countdowns only after the
// score callback. Keep the early recording valid for skipped result screens.
using ResultInit = I64 (*)(Byte, I64);
ResultInit result_init{};
void complete_display() noexcept {
    const auto* ctx = read<const Byte*>(image, profile->context);
    if (ctx != image + 0x8f5540) return;
    for (int seat = 0; seat < 2; ++seat) {
        auto& play = plays[seat];
        auto& pending = play.pending;
        if (pending.text.empty()) continue;
        if (play.chart || play.slot != read<int>(ctx, 16) || !ctx[138 + seat] ||
            play.take.music_id != read<int>(stage(play), profile->music)) {
            pending = {};
            continue;
        }
        const unsigned a = read<unsigned>(image, 0x2f5a690 + 4 * seat);
        const unsigned p = read<unsigned>(image, 0x2f5a6a0 + 4 * seat);
        if ((a != 0 && a != 2) || (p != 0 && p != 2)) { pending = {}; continue; }
        auto outcome = pending.result;
        outcome.achievement_record = a == 2;
        outcome.phrase_record = p == 2;
        outcome.from_ui = true;
        const auto& display = play.take.display;
        const int clock = pf_clock(display.pf_mode);
        if (clock >= 0) outcome.clock = clock;
        if (display.registered && ctx[249 + seat]) {
            const int after = read<int>(ctx, 520 + 12 * seat);
            if (after >= 0 && after <= 999999) outcome.skill = after;
        }
        try {
            finalize(pending, outcome);
        } catch (...) {
            log_warning("Playlog: P{} kept early result; unable to finalize display metadata", seat + 1);
        }
        pending = {};
    }
}
I64 on_result_init(Byte flag, I64 arg) {
    const auto ret = result_init(flag, arg);
    complete_display();
    return ret;
}

// A PF slot can already belong to the next song when settlement arrives.
// Preserve the recorded song and decline the unrelated final statistics.
bool snapshot_result(Take& take, const Byte* row) {
    if (read<int>(row, profile->music) != take.music_id) return false;
    const bool delta = profile->date == 2025122301;
    const unsigned base = final_score_field();
    const unsigned flags = base + (delta ? 28 : 32);
    // Same native settlement fields as premium_history::copy_row / premium_stage.
    take.result = {read<int>(row, base), read<int>(row, delta ? 28 : 32),
        read<std::int8_t>(row, flags + 12), read<int>(row, flags + 20),
        row[1] != 0 && row[delta ? 7 : 8] == 0, row[flags + 1] != 0, row[flags] != 0};
    snapshot_records(take, row);
    for (unsigned i = 0; i < grades; ++i)
        take.native_counts[i] =
            read<int>(row, (profile->date == 2025122301 ? 8 : 12) + i * 4);
    return true;
}

void finish(Play& play, bool complete) noexcept {
    auto& take = play.take;
    if (!take.hits.empty()) {
        try {
            if (complete && !snapshot_result(take, stage(play))) {
                log_warning("Playlog: P{} stage changed before settlement; keeping partial take",
                    take.player + 1);
                complete = false;
            }
            save(take, complete, complete && result_init ? &play.pending : nullptr);
        } catch (...) {
            log_warning("Playlog: could not save P{}; check playlog permissions and disk space",
                take.player + 1);
        }
    }
    take.hits.clear();
    take.chart.clear();
    take.frames.clear();
    take.frames_dropped = 0;
    take.result = {};
    take.grid.clear();
    take.native_counts.fill(0);
    take.skipped = 0;
    play.chart   = nullptr;
}

void begin(Play& play, const Byte* chart, int slot, int player, bool drums) {
    // An empty or partially initialized SQ3T can become usable in place.
    // Retry validation without repeatedly flushing or logging a rejected slot.
    const bool retry = !play.events && play.chart == chart && play.slot == slot;
    if (!retry) {
        finish(play, false);
        play.pending = {};
        play.chart = chart;
        play.slot = slot;
    }
    play.last_frame = -1;
    play.events = chart_size(chart, false);
    if (!play.events || chart[22] > 4 || chart[23] > 2 || (chart[23] == 0) != drums) {
        play.events = 0;
        if (!retry)
            log_warning("Playlog: P{} waiting for a valid sequence header", player + 1);
        return;
    }
    auto& take      = play.take;
    take.player     = player;
    take.part       = chart[23];
    take.difficulty = chart[22];
    take.build      = profile->date;
    take.music_id =
        read<int>(image + profile->rows + player * profile->stride + slot * profile->row_size,
            profile->music);
    take.automatic = false;
    take.auto_patch_present = auto_patch;
    snapshot_display(take);
    snapshot_settings(play);
    snapshot_sequence(play);
    const auto* grid = read<const Byte*>(image, profile->seeker);
    const auto count = chart_size(grid, true);
    for (unsigned i = 0; i < count; ++i) {
        const auto* e       = grid + 32 + 64 * i;
        const unsigned type = read<unsigned>(e, 4);
        if (type == 5 || type == 6)
            take.grid.push_back({read<unsigned>(e), read<unsigned>(e, 16), type == 5});
    }
}

// DELTA's high-resolution drum path resolves the signed delta on the input
// thread, then scores the same SQ3 event on the play thread. Do not reuse the
// last HUD value for that path. Never hold the lock across a game call.
struct DrumSample {
    const Byte* event;
    unsigned tick;
    float delta;
};
std::array<DrumSample, queue_size> drums{};
SRWLOCK drum_lock = SRWLOCK_INIT;
DrumSample& sample(const Byte* e) {
    return drums[(reinterpret_cast<uintptr_t>(e) >> 6) % queue_size];
}
void on_drum(
    unsigned lane, const Byte* note, float delta, float distance, int reserved, char sound) {
    if (note && lane < 9 && std::isfinite(delta) && std::abs(delta) <= 32.999f) {
        AcquireSRWLockExclusive(&drum_lock);
        sample(note) = {note, read<unsigned>(note), delta};
        ReleaseSRWLockExclusive(&drum_lock);
    }
    drum_input(lane, note, delta, distance, reserved, sound);
}

float drum_delta(const Byte* e) {
    AcquireSRWLockExclusive(&drum_lock);
    auto& s         = sample(e);
    // Different SQ3 events can share a ring slot. Only consume our sample.
    float raw = unknown;
    if (s.event == e && s.tick == read<unsigned>(e)) {
        raw = s.delta;
        s = {};
    }
    ReleaseSRWLockExclusive(&drum_lock);
    return raw;
}

// Only the game's own final scoring call emits a judgement. Pair it with the
// changed event in this pass, not the nearest timestamp or a sequence counter:
// alternate GF candidates and simultaneous drum hits can share a timestamp.
struct Pass {
    Play* play{};
    const Byte* pending[queue_size];
    unsigned count{};
    bool async{};
    int frame_index{-1};
};
thread_local Pass* active_pass;

void prepare(Pass& pass, int player, int frame, bool precision) {
    if (unsigned(player) >= 2 || !image[profile->active + player])
        return;
    const auto* ctx = read<const Byte*>(image, profile->context);
    if (!ctx)
        return;
    const unsigned slot   = read<unsigned>(ctx, 16);
    const auto instrument = read<unsigned>(image, profile->instrument);
    if (slot >= 23 || instrument > 1)
        return;
    // DELTA's options page calls the same gameplay dispatcher with a short
    // internal preview sequence. Filter it before begin() can create a take,
    // even if the next chart reuses the exact pointer and stage slot.
    const auto* row = image + profile->rows + profile->stride * player + profile->row_size * slot;
    const int music = read<int>(row, profile->music);
    if (profile->date == 2025122301) {
        // Do not discard a normal first frame solely because the menu left a
        // stale selector. 2EE230 sets the preview flag before dispatching it.
        if (preview_id(music) ||
            (preview_id(read<int>(ctx, 124)) && image[0x3008c67f] == 1)) {
            auto& play = plays[player];
            if (play.chart) finish(play, false);
            play.pending = {};
            return;
        }
    }
    const bool dm      = instrument == 0;
    const Byte* seeker = image + profile->seeker + seeker_size * (dm ? 1 : 2 + player);
    const Byte* chart  = read<const Byte*>(seeker);
    if (!chart)
        return;
    auto& play = plays[player];
    // The seeker can overwrite the chart in place with no large clock rewind.
    // A new identity must never inherit the previous take's chips or history.
    const bool changed = play.chart == chart && play.events && (play.take.music_id != music ||
        play.take.part != chart[23] || play.take.difficulty != chart[22] ||
        play.events != read<unsigned>(chart, 16));
    if (!play.events || play.chart != chart || play.slot != int(slot) || changed ||
        frame + 300LL < play.last_frame)
        begin(play, chart, slot, player, dm);
    const int previous_frame = play.last_frame;
    play.last_frame = frame;
    if (!play.events)
        return;
    play.take.automatic |= image[profile->active - 5] != 0 || ctx[profile->automatic] != 0;
    pass.play        = &play;
    pass.async       = dm && precision;
    auto& take = play.take;
    if (take.frames.size() < max_events * 2) {
        Frame f;
        f.tick = frame;
        f.pf_clock = pf_clock(take.display.pf_mode);
        inputs.poll(f, player, dm);
        if (play.options) {
            const bool delta = profile->date == 2025122301;
            f.speed = read<int>(play.options, 4 * (delta ? 4 : 1));
            f.line = read<int>(play.options, 4 * (delta ? 21 : 6));
        }
        pass.frame_index = int(take.frames.size());
        take.frames.push_back(f);
    } else ++take.frames_dropped;
    const auto head  = read<unsigned>(seeker, 0x4010);
    const auto count = read<unsigned>(seeker, 0x401c);
    if (count > queue_size)
        return;
    const auto first = reinterpret_cast<uintptr_t>(chart + 32);
    for (unsigned i = 0; i < count; ++i) {
        const Byte* e     = read<const Byte*>(seeker, 16 + 8 * ((head + i) % queue_size));
        const auto offset = reinterpret_cast<uintptr_t>(e) - first;
        if (offset % 64 || offset / 64 >= play.events || read<unsigned>(e, 4) != 16 || (e[52] & 1))
            continue;
        const int chip = play.chip_index[offset / 64];
        if (chip >= 0) {
            auto& target = take.chart[chip];
            if (I64(target.tick) > previous_frame && I64(target.tick) <= frame)
                target.lane = e[48];
        }
        unsigned phase = e[60] & 15;
        if (phase == 0 || (pass.async && phase == 3))
            pass.pending[pass.count++] = e;
    }
}

void observe(unsigned seat, int grade) {
    auto* pass = active_pass;
    if (!pass || !pass->play || unsigned(grade) >= grades)
        return;
    auto& play = *pass->play;
    auto& take = play.take;
    if (unsigned(take.player) != seat)
        return;
    const Byte* note = nullptr;
    unsigned matches = 0;
    // A simultaneous hit and timeout can both change before the first score
    // callback. Leave the opposite phase for its own callback in this pass.
    const int expected = grade == miss ? 1 : 2;
    for (unsigned i = 0; i < pass->count; ++i) {
        const auto* e = pass->pending[i];
        if (!e || (e[60] & 15) != expected) continue;
        pass->pending[i] = nullptr;
        note = e;
        ++matches;
    }
    if (take.hits.size() == max_events) {
        ++take.skipped;
        return;
    }
    Hit h{-1, play.last_frame, 0, 0, 0, -1, grade, unknown, false};
    h.frame_index = pass->frame_index;
    if (matches == 1) {
        h.event = static_cast<int>((note - play.chart - 32) / 64);
        h.tick  = read<unsigned>(note);
        h.pulse = read<unsigned>(note, 16);
        h.lane  = note[48];
        const int chip = play.chip_index[h.event];
        if (chip >= 0) take.chart[chip].lane = h.lane;
        h.wail  = take.part && (note[50] & 1);
        if (take.part)
            h.hold = read<unsigned>(note, 8);
        if (grade != miss) {
            const auto* ctx = read<const Byte*>(image, profile->context);
            if (pass->async)
                h.native_delta = drum_delta(note);
            else if (profile->date == 2025122301)
                h.native_delta = read<float>(ctx, profile->timing + 4 * seat);
            else
                h.native_delta = static_cast<float>(read<int>(ctx, profile->timing + 40 * seat));
            if (std::abs(h.native_delta) > 60)
                h.native_delta = unknown;
        }
    }
    // An extra pick can score MISS without consuming an SQ3 event. Keep the
    // event null; only retain an unambiguous in-window candidate as evidence.
    if (grade == miss && take.part && h.event < 0 && h.frame_index >= 0 &&
        take.frames[h.frame_index].pick > 0) {
        for (unsigned i = 0; i < pass->count; ++i) {
            const auto* e = pass->pending[i];
            if (!e || (e[60] & 15) != 0 || std::abs(I64(read<unsigned>(e)) - h.frame) >= 60) continue;
            if (h.candidate >= 0) { h.candidate = -1; break; }
            h.candidate = int((e - play.chart - 32) / 64);
        }
    }
    take.hits.push_back(h);
}

int on_delta_pass(int player, I64 frame, char a3, unsigned option) {
    Pass pass;
    prepare(pass, player, static_cast<int>(frame), option == 2);
    auto* previous = active_pass;
    active_pass    = &pass;
    const auto r   = delta_pass(player, frame, a3, option);
    active_pass    = previous;
    if (pass.frame_index >= 0 && size_t(pass.frame_index) < pass.play->take.frames.size())
        pass.play->take.frames[pass.frame_index].progress = progress(*pass.play);
    return r;
}
I64 on_legacy_pass(int player, int frame) {
    Pass pass;
    prepare(pass, player, frame, false);
    auto* previous = active_pass;
    active_pass    = &pass;
    const auto r   = legacy_pass(player, frame);
    active_pass    = previous;
    if (pass.frame_index >= 0 && size_t(pass.frame_index) < pass.play->take.frames.size())
        pass.play->take.frames[pass.frame_index].progress = progress(*pass.play);
    return r;
}
// Event transitions must be observed before native scoring; score and combo
// must be sampled after it, including multiple judgements in the same frame.
size_t before_score(unsigned player, int grade) {
    if (!active_pass || !active_pass->play) return max_events;
    auto& hits = active_pass->play->take.hits;
    const auto index = hits.size();
    observe(player, grade);
    return index < hits.size() ? index : max_events;
}
void after_score(size_t index) {
    if (index == max_events || !active_pass || !active_pass->play) return;
    auto& play = *active_pass->play;
    if (index < play.take.hits.size()) play.take.hits[index].progress = progress(play);
}
I64 on_delta_score(unsigned player, I64 grade, I64 a3, I64 a4, char a5) {
    const auto index = before_score(player, static_cast<int>(grade));
    const auto result = delta_score(player, grade, a3, a4, a5);
    after_score(index);
    return result;
}
I64 on_legacy_score(unsigned player, int grade) {
    const auto index = before_score(player, grade);
    const auto result = legacy_score(player, grade);
    after_score(index);
    return result;
}
void finish_all() {
    for (auto& play : plays)
        finish(play, true);
    AcquireSRWLockExclusive(&drum_lock);
    drums.fill({});
    ReleaseSRWLockExclusive(&drum_lock);
}
void on_result() {
    result();
    finish_all();
}
I64 on_alternate() {
    const auto r = alternate();
    finish_all();
    return r;
}
I64 on_wave_alternate(I64 a, I64 b, I64 c, I64 d) {
    const auto r = wave_alternate(a, b, c, d);
    finish_all();
    return r;
}

struct Hook {
    Code code;
    void* target;
    void** original;
};
void install_game(Byte* game, const Profile& p) {
    image              = game;
    const bool delta   = p.date == 2025122301;
    const bool wave    = p.date == 2025042300 || p.date == 2025021201;
    const Hook hooks[] = {
        delta ? Hook{p.pass, (void*)on_delta_pass, (void**)&delta_pass}
              : Hook{p.pass, (void*)on_legacy_pass, (void**)&legacy_pass},
        delta ? Hook{p.score, (void*)on_delta_score, (void**)&delta_score}
              : Hook{p.score, (void*)on_legacy_score, (void**)&legacy_score},
        {p.finish, (void*)on_result, (void**)&result},
        wave ? Hook{p.alternate, (void*)on_wave_alternate, (void**)&wave_alternate}
             : Hook{p.alternate, (void*)on_alternate, (void**)&alternate},
        {async_drum, (void*)on_drum, (void**)&drum_input},
    };
    const std::span selected(hooks, delta ? 5 : 4);
    MD5 digest;
    auto check = [&](const Code& code) {
        if (code.rva + code.length > p.size || !readable(game + code.rva, code.length, true))
            throw std::runtime_error("unavailable judgement routine");
        digest.add(game + code.rva, code.length);
    };
    for (const auto& hook : selected)
        check(hook.code);
    if (delta)
        for (const auto& code : delta_timing)
            check(code);
    const auto hash = digest.getHash();
    // These two known external AutoPlay configurations keep the hook sites
    // intact. Patch availability does not mean the player used AutoPlay.
    auto_patch = (p.date == 2025122301 && hash == "3f07a43341e6f8d8df56de8f520f983f") ||
                 (p.date == 2025042300 && hash == "35bced85f0c206031093779fb75a2ad6");
    if (!auto_patch && hash != p.digest)
        throw std::runtime_error("modified judgement code");
    if (!readable(game + p.seeker, seeker_size * 4, true) || !readable(game + p.context, 8, true) ||
        !readable(game + p.active - 5, 7, true) || !readable(game + p.instrument, 4, true) ||
        !readable(game + p.rows, p.stride + p.row_size * 23, true))
        throw std::runtime_error("unexpected game data layout");
    for (auto& play : plays) {
        play.chip_index.reserve(max_events);
        play.take.chart.reserve(max_events);
        play.take.frames.reserve(max_events * 2);
        play.take.hits.reserve(max_events);
        play.take.grid.reserve(max_events);
    }
    if ((delta && !readable(game + 0x3008c67f, 1, true)) || !readable(game + layout(p).pf_mode, 8, true))
        throw std::runtime_error("unexpected Playlog context layout");
    inputs.init(delta);
    unsigned added = 0;
    for (const auto& hook : selected) {
        if (MH_CreateHook(game + hook.code.rva, hook.target, hook.original) != MH_OK) {
            while (added)
                MH_RemoveHook(game + selected[--added].code.rva);
            throw std::runtime_error("could not register judgement hooks");
        }
        ++added;
    }
    profile = &p;
    // Keep the result UI readback optional, independent of score collection.
    // 39F5B0 has no base relocations. Unrecognized code uses settlement only.
    if (delta) {
        auto* ui = game + 0x39f5b0;
        constexpr unsigned length = 0x3a16f4 - 0x39f5b0;
        if (!readable(ui, length, true) || !readable(game + 0x2f5a690, 24, true) ||
            MD5()(ui, length) != "75ba67523a8ba56f226bc6c6fec905d3" ||
            MH_CreateHook(ui, (void*)on_result_init, (void**)&result_init) != MH_OK) {
            result_init = nullptr;
            log_warning("Playlog: display flags unavailable; using settlement fields only");
        }
    }
    log_info("Playlog: {} registered; output ./playlog{}", p.date,
        auto_patch ? " (AutoPlay patch present, not an activity flag)" : "");
}
} // namespace

void install() {
    if (profile)
        return;
    try {
        for (const auto& p : profiles) {
            auto* game = reinterpret_cast<Byte*>(
                GetModuleHandleW(p.date == 2025122301 ? L"gdxg.dll" : L"game.dll"));
            if (!game)
                continue;
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(game);
            if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 4096)
                continue;
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(game + dos->e_lfanew);
            if (nt->Signature == IMAGE_NT_SIGNATURE &&
                nt->FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64 &&
                nt->FileHeader.TimeDateStamp == p.stamp &&
                nt->OptionalHeader.SizeOfImage == p.size) {
                install_game(game, p);
                return;
            }
        }
    } catch (const std::exception& e) {
        log_warning("Playlog inactive: {}", e.what());
    }
}
} // namespace playlog

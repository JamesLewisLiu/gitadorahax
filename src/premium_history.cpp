#include "premium_history.hpp"
#include "premium_clock.hpp"
#include "log.hpp"
#include "3rd_party/MinHook.h"

#include <algorithm>
#include <cstring>
#include <mutex>

namespace premium_history {
namespace {
using Byte = std::uint8_t;
Byte* base;
// Separate from the 20 PF score slots: the native scene selector has 23
// scratch entries, with a completed count of 23 meaning end of play.
constexpr int native_stage_slots = 23;
struct Profile {
    unsigned timestamp, size, mode, counter, rows, player_stride, row_size;
    unsigned active, context_ptr, discard_index, copy, store, advance, reset;
    unsigned frame, frame_size;
    const char* frame_digest;
};
constexpr Profile profiles[] = {
    {0x69435e80,0x35b68000,0x2927bb0,0x292a200,0x292d6e0,2322584,832,
     0x34bc6055,0,1867,0x276890,0x1eecd0,0x1ef500,0x1f20e0,
     0x1f3170,0x1e1,"c5a1ef0a7f7a93fba26cedb3435613e2"},
    {0x65c44dda,0x2719000,0xf9cd6c,0xf9f3ec,0xfa3078,2888488,736,
     0x262b95d,0x1da568,1888,0x9d170,0x11b7d0,0x11b490,0x11a100,
     0x112a70,0x346,"ce22049658e65b70b8c0b7d2a8734f18"},
    {0x67a4777e,0x2692000,0xf2f0ec,0xf31738,0xf34bf8,2292240,800,
     0x259f7ad,0x1f2568,1894,0x95a50,0x1222e0,0x122080,0x120df0,
     0x1195a0,0x2f1,"e3fbf0b63748fe2425bcf4d7732c1fd1"},
    {0x67fc856a,0x2695000,0xf3215c,0xf347a8,0xf37c68,2292240,800,
     0x25a281d,0x1f5568,1894,0x95920,0x1221e0,0x121f80,0x120cf0,
     0x1194a0,0x2f1,"ab35e468a96cce4cadb0fcb3c939a247"},
};
const Profile* profile;
int* (*copy_stage)();
std::intptr_t (*store_player)(int, int, const void*);
std::int64_t (*prepare_play)();
int* (*prepare_chart)(void*, std::int64_t, std::int64_t, int);
std::int64_t (*advance)(char, char);
std::int64_t (*reset_session)();
std::int64_t (*merge_song)(Byte*);
std::int64_t (*delta_frame)(std::int64_t, std::int64_t);
std::int64_t (*legacy_frame)();
ClockCycle clock_cycle;

std::mutex guard;
struct Round {
    std::array<Row, 2> rows;
    std::array<bool, 2> present{};
};
std::array<Round, max_rounds> rounds;
unsigned count;
unsigned round_limit = max_rounds;
std::uint64_t generation;
bool next_round = true;
int previous_index = -1;
int previous_counter = -1;

int& native_int(size_t offset) {
    return *reinterpret_cast<int*>(base + offset);
}

bool timed() {
    const int mode = native_int(profile->mode);
    return mode == 1 || mode == 2;
}

void reset() {
    count = 0;
    next_round = true;
    previous_counter = previous_index = -1;
}

void prepare_clock() {
    const unsigned mode = profile->mode;
    clock_cycle.before_tick(native_int(mode), native_int(mode + 4), base[mode + 8] != 0);
}

std::int64_t on_delta_frame(std::int64_t a1, std::int64_t a2) {
    prepare_clock();
    return delta_frame(a1, a2);
}

std::int64_t on_legacy_frame() {
    prepare_clock();
    return legacy_frame();
}

std::int64_t session_reset() {
    std::lock_guard lock(guard);
    clock_cycle.reset();
    reset();
    return reset_session();
}

void begin_play() {
    std::lock_guard lock(guard);
    if (!timed() || (native_int(0x2927ba8) == 0 && native_int(profile->counter) == 0))
        reset();
    next_round = true;
}

std::int64_t on_prepare_play() {
    begin_play();
    return prepare_play();
}

int* on_prepare_chart(void* context, std::int64_t a2, std::int64_t a3, int a4) {
    begin_play();
    return prepare_chart(context, a2, a3, a4);
}

// Normalize the score fields read by each original gameend packer into the
// M32-007 layout used by the stage writer. Never follow pointers in legacy rows.
void copy_row(Row& out, const Byte* source, unsigned size) {
    if (size == sizeof(Row)) {
        std::memcpy(out.data(), source, out.size());
        std::memset(out.data() + 552, 0, sizeof(void*));
        return;
    }
    out.fill(0);
    const bool fuzz = size == 736;
    const Byte* pivot = source + (fuzz ? 376 : 424);
    auto copy = [&](unsigned dest, int offset, size_t length) {
        std::memcpy(out.data() + dest, pivot + offset, length);
    };
    out[0] = source[0];
    out[1] = source[1];
    out[7] = source[8];
    std::memcpy(out.data() + 8, source + 12, 24); // judgments and combo
    copy(128, -292, 4); // score
    copy(156, -260, 3); // excellent, full combo, bass chart selector
    copy(168, -248, 1);
    copy(176, -240, 4);
    copy(220, -192, 4);
    copy(232, -180, 4);
    copy(264, -144, 10); // meter and progress
    copy(304, -104, 8);  // play timestamp
    copy(324, -84, 4);
    copy(332, -76, 4);
    out[740] = 2; // legacy gameend keys use difficulty + bass selector
    if (fuzz) {
        out[740] = 0xfe; // FUZZ UP gameend has no FAST/SLOW judgment fields.
    } else {
        copy(36, -384, 12);
        copy(60, -360, 12);
    }
}

void record(int player, int index) {
    if (!timed() || player < 0 || player >= 2 || index < 0 || index >= native_stage_slots)
        return;
    const Byte* src = base + profile->rows + profile->player_stride * player + profile->row_size * index;
    if (!src[0])
        return;
    std::lock_guard lock(guard);
    const int counter = native_int(profile->counter);
    if (index == 0 && (previous_counter > counter || previous_index > 0))
        reset();
    if (next_round || index != previous_index || counter != previous_counter) {
        if (count >= round_limit)
            return;
        if (count == 0)
            ++generation;
        rounds[count++].present.fill(false);
        if (count == native_rounds + 1 || count == native_stage_slots + 1 || count == round_limit)
            log_info("PREMIUM FREE: captured stage {}/{} (session {})", count, round_limit, generation);
        next_round = false;
        previous_counter = counter;
        previous_index = index;
    }
    auto& round = rounds[count - 1];
    copy_row(round.rows[player], src, profile->row_size);
    round.present[player] = true;
}

int* on_copy_stage() {
    auto* result = copy_stage();
    // The split game.dll versions return the last copy result; their active
    // chart context lives in a separate native pointer.
    auto* context = profile->context_ptr ? *reinterpret_cast<int**>(base + profile->context_ptr) : result;
    if (context && context[profile->discard_index] == 0) {
        for (int player = 0; player < 2; ++player)
            if (base[profile->active + player])
                record(player, context[4]);
    }
    return result;
}

std::intptr_t on_store_player(int player, int index, const void* row) {
    const auto result = store_player(player, index, row);
    record(player, index);
    return result;
}

std::int64_t on_advance(char skip, char a2) {
    if (!timed()) return advance(skip, a2);

    // All four builds have separate completed, remaining and play-serial
    // fields. Only the last one (profile->counter) identifies new captures.
    auto& completed = native_int(profile->counter - 16);
    auto& remaining = native_int(profile->counter - 8);
    auto& ticks = native_int(profile->mode + 4);
    unsigned played;
    {
        std::lock_guard lock(guard);
        played = count;
    }
    if (played >= round_limit) {
        // Account for the last song exactly once before the caller chooses
        // its next scene. A skipped native advance must not reopen selection.
        clock_cycle.reset();
        ticks = 0;
        const auto result = advance(skip, a2);
        remaining = 0;
        log_info("PREMIUM FREE: stage limit {} reached; final settlement", played);
        return result;
    }

    // Native advance ends PF at 23 even with time left, and the next-slot
    // selector rejects 23. Reuse scratch index 22 on extended plays only.
    // Never refill the clock or revive an already terminated credit.
    constexpr int last = native_stage_slots - 1;
    if (played >= native_stage_slots && !skip && ticks > 0 && remaining > 0 && completed == last) {
        --completed;
        const auto result = advance(skip, a2);
        completed = last; // Also restore the index if native accounting was skipped.
        return result;
    }
    return advance(skip, a2);
}

int row_value(const Row& row, unsigned offset) {
    int value;
    std::memcpy(&value, row.data() + offset, sizeof(value));
    return value;
}

// DELTA rebuilds the song list and SKILL targets from saved bests and the
// fixed stage bank. Reapply displaced plays before the game ranks HOT/OTHER.
void merge_best(Byte* player, const Row& row, bool guitar) {
    const int difficulty = row_value(row, 220);
    if (difficulty < 0 || difficulty > 4 || row_value(row, 740) != 2) return;
    const bool bass = guitar && row[158] != 0;
    const unsigned chart = difficulty + (bass ? 5 : 0);
    auto& best_perc = *reinterpret_cast<int*>(player + 636 + chart * 4);
    if (!row[1] || row[2]) {
        best_perc = std::max(best_perc, -1);
        return;
    }
    best_perc = std::max(best_perc, row_value(row, 176));
    auto& best_skill = *reinterpret_cast<std::int16_t*>(player + 622);
    const int skill = row_value(row, 172);
    if (skill > best_skill) {
        best_skill = static_cast<std::int16_t>(skill);
        player[621] = static_cast<Byte>(difficulty + (bass ? 4 : 0));
    }
    // The native copies point row+552 at the inline options at +560.
    // Follow the same GF/DM exclusions for both the clear mask and grade.
    // Grades are one-based, four difficulties with a five-byte part stride.
    if (row_value(row, 608) == 0 && (!guitar || row_value(row, 612) == 0)) {
        const int level = std::max(0, difficulty - 1);
        auto& grade = player[960 + (bass ? 5 : 0) + level];
        grade = std::max(grade, static_cast<Byte>(row[168] + 1));
        if (difficulty > 0)
            *reinterpret_cast<std::uint32_t*>(player + 616) |= 1u << (level + (bass ? 4 : 0));
    }
    if (row[157]) *reinterpret_cast<std::uint16_t*>(player + 624) |= 1u << chart;
    if (row[156]) *reinterpret_cast<std::uint16_t*>(player + 626) |= 1u << chart;
}

std::int64_t on_merge_song(Byte* entry) {
    const auto result = merge_song(entry);
    if (!timed() || native_int(0x30062190) <= 0) return result;
    std::lock_guard lock(guard);
    if (count <= native_rounds) return result;
    const auto* music = *reinterpret_cast<const int* const*>(entry + 2168);
    if (!music) return result;
    const bool guitar = native_int(0x3006218c) == 0;
    for (int seat = 0; seat < 2; ++seat) {
        if (!base[0x292a238 + profile->player_stride * seat]) continue;
        // The first 19 and the latest result are already in the native bank.
        for (unsigned i = native_rounds - 1; i + 1 < count; ++i) {
            const auto& round = rounds[i];
            if (round.present[seat] && row_value(round.rows[seat], 232) == *music)
                merge_best(entry + 768 * seat, round.rows[seat], guitar);
        }
    }
    return result;
}

struct Hook {
    unsigned rva;
    std::array<Byte, 8> prefix;
    void* target;
    void** trampoline;
};
std::vector<Hook> hooks;
const Hook delta_hooks[] = {
    {0x276890, {0x48,0x89,0x5c,0x24,0x18,0x48,0x89,0x6c}, (void*)on_copy_stage, (void**)&copy_stage},
    {0x1eecd0, {0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74}, (void*)on_store_player, (void**)&store_player},
    {0x2b7e30, {0x40,0x55,0x41,0x54,0x41,0x55,0x41,0x56}, (void*)on_prepare_play, (void**)&prepare_play},
    {0x2ecf10, {0x48,0x8b,0xc4,0x41,0x56,0x48,0x81,0xec}, (void*)on_prepare_chart, (void**)&prepare_chart},
    {0x1ef500, {0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74}, (void*)on_advance, (void**)&advance},
    {0x1f20e0, {0x48,0x83,0xec,0x28,0x33,0xc0,0x48,0x8d}, (void*)session_reset, (void**)&reset_session},
};
}

bool install(Byte* game, unsigned limit, bool cycle_timer) {
    if (!game || base || !limit || limit > max_rounds)
        return false;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(game);
    const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(game + dos->e_lfanew);
    const auto found = std::find_if(std::begin(profiles), std::end(profiles), [&](const Profile& p) {
        return p.timestamp == pe->FileHeader.TimeDateStamp && p.size == pe->OptionalHeader.SizeOfImage;
    });
    if (found == std::end(profiles))
        return false;
    profile = found;
    if (!profile->context_ptr) {
        hooks.assign(std::begin(delta_hooks), std::end(delta_hooks));
        if (limit > native_rounds)
            hooks.push_back({0x264060, {0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74},
                             (void*)on_merge_song, (void**)&merge_song});
    } else {
        hooks = {delta_hooks[0], delta_hooks[1], delta_hooks[4], delta_hooks[5]};
        hooks[0].rva = profile->copy;
        hooks[1].rva = profile->store;
        hooks[1].prefix = {0x48,0x89,0x6c,0x24,0x18,0x56,0x48,0x83};
        hooks[2].rva = profile->advance;
        if (profile->row_size == 736)
            hooks[2].prefix = {0x40,0x53,0x48,0x83,0xec,0x20,0x0f,0xb6};
        hooks[3].rva = profile->reset;
        hooks[3].prefix = {0x48,0x83,0xec,0x28,0x33,0xc0,0x48,0xc7};
    }
    for (const auto& hook : hooks)
        if (std::memcmp(game + hook.rva, hook.prefix.data(), hook.prefix.size()) != 0)
            return false;
    // Older Time Freeze patches can change the decrement. In that case
    // leave the external timer alone without disabling PF capture or limits.
    const bool use_clock = cycle_timer && MD5()(game + profile->frame, profile->frame_size) == profile->frame_digest;
    if (cycle_timer && !use_clock)
        log_warning("PREMIUM FREE: modified frame update, timer cycle not installed");
    if (use_clock) hooks.reserve(hooks.size() + 1);
    unsigned installed = 0;
    for (const auto& hook : hooks) {
        if (MH_CreateHook(game + hook.rva, hook.target, hook.trampoline) != MH_OK) {
            while (installed)
                MH_RemoveHook(game + hooks[--installed].rva);
            return false;
        }
        ++installed;
    }
    clock_cycle.reset();
    if (use_clock) {
        const Hook frame = profile->context_ptr
            ? Hook{profile->frame, {}, (void*)on_legacy_frame, (void**)&legacy_frame}
            : Hook{profile->frame, {}, (void*)on_delta_frame, (void**)&delta_frame};
        if (MH_CreateHook(game + frame.rva, frame.target, frame.trampoline) == MH_OK) {
            hooks.push_back(frame);
            log_info("PREMIUM FREE: timer cycle registered (00:30 - 15:00)");
        } else {
            log_warning("PREMIUM FREE: timer cycle unavailable");
        }
    }
    round_limit = limit;
    base = game;
    return true;
}

void uninstall() {
    if (!base)
        return;
    for (const auto& hook : hooks)
        MH_RemoveHook(base + hook.rva);
    std::lock_guard lock(guard);
    reset();
    base = nullptr;
}

Capture capture() {
    std::lock_guard lock(guard);
    Capture result;
    if (!base || !timed() || !count)
        return result;
    result.generation = generation;
    for (int player = 0; player < 2; ++player) {
        auto& rows = result.players[player];
        rows.reserve(count);
        for (unsigned i = 0; i < count; ++i) {
            if (!rounds[i].present[player])
                continue;
            result.stage_numbers[player].push_back(i + 1);
            auto& row = rows.emplace_back(rounds[i].rows[player]);
            const Byte* phrase = row.data() + 560;
            std::memcpy(row.data() + 552, &phrase, sizeof(phrase));
        }
    }
    return result;
}

History snapshot() {
    return capture().players;
}
}

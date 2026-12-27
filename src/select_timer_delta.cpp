#include "select_timer_pattern.hpp"

namespace select_timer::pattern {
// The shared tick advances a frame counter and divides it by 80 before
// decrementing the displayed seconds. Its pause checks differ between builds.
static bool is_countdown_tick(Text text, size_t target, bool delta) {
    const size_t counter = target + (delta ? 34 : 37);
    if (!bytes(text, target, {0x48, 0x83, 0xec}) || !bytes(text, target + 4, {0xb9, 1, 0, 0, 0}) ||
        !bytes(text, counter, {0x8b, 0x0d}) || !bytes(text, counter + 6, {0x88, 0x05}) ||
        !bytes(text, counter + 12, {0xff, 0xc1, 0xb8, 0x67, 0x66, 0x66, 0x66, 0x89, 0x0d}) ||
        !bytes(text, counter + 25, {0xf7, 0xe9, 0xc1, 0xfa, 5}))
        return false;
    return relative(text, counter + 2, counter + 6) == relative(text, counter + 21, counter + 25);
}

// The substep scene contains several panes. The native dispatcher loads the
// current pane, indexes a 0x70-byte table, and calls that pane's update at +0x20.
// Pane 0 is Select Music, pane 1 is customization.
static std::optional<int64_t> resolve_pane(Text text, bool delta) {
    std::optional<int64_t> selected;
    constexpr size_t window = 34;
    if (text.size() < window)
        return std::nullopt;
    for (size_t pos = 0; pos <= text.size() - window; ++pos) {
        if (!bytes(text, pos, {0x8b, 0x05}))
            continue;
        if (delta) {
            if (!bytes(
                    text, pos + 6, {0x4d, 0x8b, 0xc7, 0x48, 0x6b, 0xc8, 0x70, 0x48, 0x8d, 0x05}) ||
                !bytes(text, pos + 20,
                    {0x41, 0x8b, 0xd4, 0x48, 0x8b, 0x44, 0x01, 0x20, 0x49, 0x8b, 0xcd, 0xff, 0xd0}))
                continue;
        } else {
            if (!bytes(
                    text, pos + 6, {0x4d, 0x8b, 0xc6, 0x4c, 0x6b, 0xc8, 0x70, 0x48, 0x8d, 0x05}) ||
                !bytes(text, pos + 20,
                    {0x41, 0x8b, 0xd7, 0x49, 0x8b, 0xcc, 0x41, 0xff, 0x54, 0x01, 0x20}))
                continue;
        }
        const auto pane = relative(text, pos + 2, pos + 6);
        if (relative(text, pos + 16, pos + 20) + 8 != pane)
            continue;
        if (selected)
            return std::nullopt;
        selected = pane;
    }
    return selected;
}

std::optional<Target> late_at(Text text, size_t caller) {
    // State 6 in music selection runs the countdown, then processes the UI.
    // Other scenes call the shared tick directly.
    if (!bytes(text, caller, {0x83, 0x3d}) || text[caller + 6] != 6)
        return std::nullopt;
    const bool delta = bytes(text, caller + 7,
        {0x4d, 0x8b, 0xf0, 0x8b, 0xfa, 0x48, 0x8b, 0xf1, 0x45, 0x8d, 0x67, 1, 0x45, 0x8d, 0x6f, 8,
            0x0f, 0x85});
    if (!delta && !bytes(text, caller + 7,
                      {0x49, 0x8b, 0xe8, 0x44, 0x8b, 0xfa, 0x4c, 0x8b, 0xf1, 0x44, 0x8d, 0x63, 1,
                          0x0f, 0x85}))
        return std::nullopt;
    const auto call = caller + (delta ? 29 : 26);
    if (text[call] != 0xe8 || text[call + 5] != 0xe8 || !bytes(text, call + 10, {0x44, 0x38, 0x25}))
        return std::nullopt;

    const auto address = relative(text, call + 1, call + 5);
    if (address < 0 || static_cast<uint64_t>(address) >= text.size())
        return std::nullopt;
    const auto update   = static_cast<size_t>(address);
    const uint8_t stack = delta ? 0x48 : 0x38;
    if (text.size() - update < 96)
        return std::nullopt;

    // The selection pause, active PF time, and shared pause all branch to
    // the same return. PF mode and the remaining frame count are adjacent dwords.
    if (!bytes(text, update, {0x48, 0x83, 0xec, stack, 0x80, 0x3d}) ||
        !bytes(text, update + 10, {0, 0x0f, 0x85}) || !bytes(text, update + 17, {0x83, 0x3d}) ||
        !bytes(text, update + 23, {0, 0x74, 13, 0x83, 0x3d}) ||
        !bytes(text, update + 32, {0, 0x0f, 0x8f}) || !bytes(text, update + 39, {0x80, 0x3d}) ||
        !bytes(text, update + 45, {0, 0x0f, 0x85}) || !bytes(text, update + 52, {0x8b, 0x05}))
        return std::nullopt;
    const auto mode = relative(text, update + 19, update + 24);
    const auto exit = relative(text, update + 13, update + 17);
    if (mode + 4 != relative(text, update + 28, update + 33) ||
        exit != relative(text, update + 35, update + 39) ||
        exit != relative(text, update + 48, update + 52) || exit <= address ||
        static_cast<uint64_t>(exit) >= text.size() ||
        !bytes(text, static_cast<size_t>(exit), {0x48, 0x83, 0xc4, stack, 0xc3}))
        return std::nullopt;
    // Find the single stack-restoring tail jump to the verified shared tick.
    std::optional<size_t> tick;
    for (size_t pos = update; pos + 9 <= static_cast<size_t>(exit); ++pos) {
        if (!bytes(text, pos, {0x48, 0x83, 0xc4, stack, 0xe9}))
            continue;
        const auto tail = relative(text, pos + 5, pos + 9);
        if (tail < 0 || static_cast<uint64_t>(tail) >= text.size() ||
            !is_countdown_tick(text, static_cast<size_t>(tail), delta))
            continue;
        if (tick)
            return std::nullopt;
        tick = static_cast<size_t>(tail);
    }
    if (!tick)
        return std::nullopt;
    const auto pane = resolve_pane(text, delta);
    if (!pane)
        return std::nullopt;
    return Target{update, mode, *tick, call + 5, *pane};
}
} // namespace select_timer::pattern

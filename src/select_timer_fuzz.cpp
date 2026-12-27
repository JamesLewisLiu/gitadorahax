#include "select_timer_pattern.hpp"

namespace select_timer::pattern {
std::optional<Target> fuzz_at(Text text, size_t state) {
    // The selection dispatcher runs the timer and UI in state 6. Its alternate
    // path rejoins immediately after recording whether the PF timer is active.
    if (!bytes(text, state, {0x83, 0x3d}) ||
        !bytes(text, state + 6, {6, 0x45, 0x8d, 0x6c, 0x24, 1, 0x0f, 0x85}) ||
        text[state + 18] != 0xe8 || text[state + 23] != 0xe8 ||
        !bytes(text, state + 28, {0x44, 0x38, 0x2d}))
        return {};
    const auto alt = relative(text, state + 14, state + 18);
    const auto fn  = relative(text, state + 19, state + 23);
    if (alt < 25 || alt + 12 > static_cast<int64_t>(text.size()) || fn < 0 ||
        fn + 32 > static_cast<int64_t>(text.size()))
        return {};
    const auto gate   = static_cast<size_t>(alt) - 25;
    const auto update = static_cast<size_t>(fn);
    if (!bytes(text, gate, {0x44, 0x39, 0x25}) ||
        !bytes(text, gate + 7, {0x74, 0x15, 0x44, 0x39, 0x25}) ||
        !bytes(text, gate + 16, {0x0f, 0x9f, 0x05}) || !bytes(text, gate + 23, {0xeb, 5, 0xe8}) ||
        !bytes(text, gate + 30, {0x48, 0x63, 0x05}) ||
        relative(text, state + 2, state + 7) != relative(text, gate + 33, gate + 37))
        return {};
    const auto mode = relative(text, gate + 3, gate + 7);
    if (mode + 4 != relative(text, gate + 12, gate + 16) ||
        !bytes(text, update, {0x48, 0x83, 0xec, 0x38, 0x80, 0x3d}) ||
        !bytes(text, update + 10, {0, 0x0f, 0x85}) || !bytes(text, update + 17, {0x80, 0x3d}) ||
        !bytes(text, update + 23, {0, 0x0f, 0x85}) ||
        relative(text, gate + 19, gate + 23) != relative(text, update + 6, update + 11))
        return {};
    const auto exit = relative(text, update + 13, update + 17);
    if (exit != relative(text, update + 26, update + 30) || exit < fn + 30 || exit - fn > 1024 ||
        exit + 5 > static_cast<int64_t>(text.size()) ||
        !bytes(text, exit, {0x48, 0x83, 0xc4, 0x38, 0xc3}))
        return {};
    const auto pane = legacy_active_pane(text, state);
    if (!pane)
        return {};
    std::optional<Target> result;
    for (size_t p = update + 30; p + 14 <= static_cast<size_t>(exit); ++p) {
        if (!bytes(text, p, {0x48, 0x8b, 0x5c, 0x24, 0x40, 0x48, 0x83, 0xc4, 0x38, 0xe9}))
            continue;
        const auto tick = relative(text, p + 10, p + 14);
        if (tick < 0 || tick + 65 > static_cast<int64_t>(text.size()) ||
            !bytes(text, tick, {0x48, 0x83, 0xec, 0x38, 0xb9, 1, 0, 0, 0, 0xff, 0x15}) ||
            !bytes(text, tick + 15, {0x84, 0xc0, 0x0f, 0x85}) ||
            !bytes(text, tick + 23, {0xff, 0x15}) ||
            !bytes(text, tick + 29, {0x84, 0xc0, 0x0f, 0x85}) ||
            !bytes(text, tick + 49, {0xff, 0xc1, 0xb8, 0x67, 0x66, 0x66, 0x66, 0x89, 0x0d}) ||
            relative(text, tick + 19, tick + 23) != relative(text, tick + 33, tick + 37) ||
            relative(text, tick + 39, tick + 43) != relative(text, tick + 58, tick + 62) || result)
            return {};
        result = Target{update, mode, static_cast<size_t>(tick), state + 23, *pane};
    }
    return result;
}
} // namespace select_timer::pattern

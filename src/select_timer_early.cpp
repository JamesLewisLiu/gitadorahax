#include "select_timer_pattern.hpp"

namespace select_timer::pattern {
std::optional<Target> early_at(Text text, size_t caller) {
    // Retail Substep state 6 handles music selection. It advances its timer
    // before updating the UI and consuming synchronized music choices.
    if (!bytes(text, caller + 6,
            {6, 0x48, 0x89, 0x6c, 0x24, 0x68, 0x48, 0x89, 0x7c, 0x24, 0x70, 0x4c, 0x89, 0x64, 0x24,
                0x78, 0x49, 0x8b, 0xe8, 0x44, 0x8b, 0xea, 0x40, 0xb6, 1, 0x41, 0xbe, 1, 0, 0, 0,
                0x4c, 0x8b, 0xe1, 0x0f, 0x85}) ||
        text[caller + 46] != 0xe8 || text[caller + 51] != 0xe8 ||
        !bytes(text, caller + 56, {0x33, 0xff, 0x44, 0x38}))
        return std::nullopt;

    const auto entry = relative(text, caller + 47);
    if (entry < 0 || static_cast<uint64_t>(entry) >= text.size())
        return std::nullopt;
    const size_t update = static_cast<size_t>(entry);
    if (!bytes(text, update, {0x48, 0x83, 0xec, 0x38, 0x80, 0x3d}) ||
        !bytes(text, update + 10, {0, 0x0f, 0x85}) || text.size() - update < 32)
        return std::nullopt;

    const auto end = relative(text, update + 13);
    if (end <= entry + 100 || end - entry > 1024 || static_cast<uint64_t>(end) >= text.size() ||
        !bytes(text, static_cast<size_t>(end), {0x48, 0x83, 0xc4, 0x38, 0xc3}))
        return std::nullopt;
    size_t warning = update + 17;
    if (bytes(text, warning, {0x80, 0x3d})) {
        if (!bytes(text, warning + 6, {0, 0x0f, 0x85}) || relative(text, warning + 9) != end)
            return std::nullopt;
        warning += 13;
    }
    if (!bytes(text, warning, {0x8b, 5}) ||
        !bytes(text, warning + 35, {0x8d, 0x73, 2, 0x0f, 0x45, 0xc3, 0x83, 0xff, 0x14}))
        return std::nullopt;

    // Both HUD layouts end by ticking the same clock. Preserve the rest of
    // this scene's update, including input, visibility, and manual decisions.
    std::optional<size_t> tick;
    unsigned tails = 0;
    for (size_t pos = warning; pos + 19 <= static_cast<size_t>(end); ++pos) {
        if (!bytes(text, pos,
                {0x48, 0x8b, 0x5c, 0x24, 0x40, 0x48, 0x8b, 0x7c, 0x24, 0x30, 0x48, 0x83, 0xc4, 0x38,
                    0xe9}))
            continue;
        const auto clock = relative(text, pos + 15);
        if (clock < 0 || static_cast<uint64_t>(clock) >= text.size())
            return std::nullopt;
        const auto target = static_cast<size_t>(clock);
        if ((tick && *tick != target) ||
            !bytes(text, target, {0x48, 0x83, 0xec, 0x38, 0xb9, 1, 0, 0, 0, 0xff, 0x15}) ||
            !bytes(text, target + 51, {0xb8, 0x67, 0x66, 0x66, 0x66, 0x83, 0xc1, 1, 0x89, 0x0d}) ||
            !bytes(text, target + 65, {0xf7, 0xe9, 0xc1, 0xfa, 5}) ||
            relative(text, target + 47) != relative(text, target + 61))
            return std::nullopt;
        tick = target;
        ++tails;
    }
    if (tails != 2)
        return std::nullopt;
    // The active subview indexes the 0x70-byte callback table. Slot zero is
    // Select Music, slot one handles customization, and three is a transition.
    // The table header starts eight bytes before the active index.
    std::optional<int64_t> pane;
    const size_t limit = update + std::min<size_t>(4096, text.size() - update);
    for (size_t pos = static_cast<size_t>(end); pos + 32 <= limit; ++pos) {
        if (!bytes(text, pos, {0x44, 0x8b, 0x1d}) || !bytes(text, pos + 7, {0x48, 0x8d, 5}) ||
            !bytes(text, pos + 14,
                {0x4d, 0x6b, 0xdb, 0x70, 0x4d, 0x8b, 0xc4, 0x41, 0x8b, 0xd5, 0x49, 0x8b, 0xce, 0x41,
                    0xff, 0x54, 3, 0x20}))
            continue;
        const auto index = relative(text, pos + 3);
        if (index != relative(text, pos + 10) + 8 || pane)
            return std::nullopt;
        pane = index;
    }
    if (!pane)
        return std::nullopt;
    return Target{update, -1, *tick, caller + 51, *pane};
}
} // namespace select_timer::pattern

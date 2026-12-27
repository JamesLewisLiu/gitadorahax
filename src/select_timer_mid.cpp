#include "select_timer_pattern.hpp"

namespace select_timer::pattern {
std::optional<int64_t> legacy_active_pane(Text text, size_t pos) {
    // Substep hosts several panes. Its pane dispatcher reads the manager's
    // active slot, stores it in a global and indexes 0x70-byte callback records.
    // Slot 0 wraps Select Music's registered init and update functions.
    const auto end = relative(text, pos + 14);
    if (end < static_cast<int64_t>(pos + 50) || static_cast<uint64_t>(end) > text.size() ||
        end - static_cast<int64_t>(pos) > 0x800)
        return std::nullopt;
    std::optional<int64_t> pane;
    for (size_t p = pos + 31; p + 21 <= static_cast<size_t>(end); ++p) {
        if (!bytes(text, p, {0x33, 0xd2, 0x48, 0x8b, 0x05}) ||
            !bytes(text, p + 9, {0x48, 0x8b, 0x48, 8, 0x8b, 0x49, 0x68, 0xe8}))
            continue;
        const auto destination = relative(text, p + 17);
        if (destination < 0 || static_cast<uint64_t>(destination) >= text.size())
            return std::nullopt;
        const auto dispatch = static_cast<size_t>(destination);
        if (!bytes(text, dispatch, {0x40, 0x53, 0x48, 0x83, 0xec, 0x30, 0x8b, 0xd9}) ||
            !bytes(text, dispatch + 13, {0x8b, 0x0d}) ||
            !bytes(text, dispatch + 70, {0x89, 0x1d}) ||
            !bytes(text, dispatch + 0x11a, {0x48, 0x6b, 0xc6, 0x70, 0x42, 0xff, 0x54, 0x20, 0x50}))
            return std::nullopt;
        const auto requested = relative(text, dispatch + 15);
        if (requested != relative(text, dispatch + 72) || pane)
            return std::nullopt;
        // Transitions record the requested pane first. The frame dispatcher
        // indexes its update callback with the active pane, including pending state 3.
        const size_t limit = dispatch + std::min<size_t>(text.size() - dispatch, 0x600);
        for (size_t q = dispatch; q + 31 <= limit; ++q) {
            if (!bytes(text, q, {0x8b, 0x05}) ||
                !bytes(text, q + 6, {0x4d, 0x8b, 0xc6, 0x4c, 0x6b, 0xc8, 0x70, 0x48, 0x8d, 0x05}) ||
                !bytes(text, q + 20,
                    {0x41, 0x8b, 0xd7, 0x49, 0x8b, 0xcc, 0x41, 0xff, 0x54, 0x01, 0x20}))
                continue;
            const auto active = relative(text, q + 2);
            if (relative(text, q + 16) != requested || active != requested + 8 || pane)
                return std::nullopt;
            pane = active;
        }
        if (!pane)
            return std::nullopt;
    }
    return pane;
}

std::optional<Target> mid_at(Text text, size_t pos) {
    // The music-selection scene runs its timer and input updates in state 6.
    if (!bytes(text, pos + 6, {6, 0x45, 0x8d, 0x6c, 0x24, 1, 0x0f, 0x85}) ||
        text[pos + 18] != 0xe8 || text[pos + 23] != 0xe8 ||
        !bytes(text, pos + 28, {0x44, 0x38, 0x2d}))
        return std::nullopt;

    auto entry = relative(text, pos + 19);
    if (entry < 0 || static_cast<uint64_t>(entry) >= text.size())
        return std::nullopt;
    size_t update = static_cast<size_t>(entry);
    if (text.size() - update < 77 || !bytes(text, update, {0x48, 0x83, 0xec, 0x38, 0x80, 0x3d}) ||
        !bytes(text, update + 10, {0, 0x0f, 0x85}) || !bytes(text, update + 17, {0x80, 0x3d}) ||
        !bytes(text, update + 23, {0, 0x0f, 0x85}) || !bytes(text, update + 30, {0x8b, 5}))
        return std::nullopt;
    // Two local pause flags share the early return. Check the pre-PF layout
    // by its paired AEP tail calls (both through the same import).
    const auto exit = relative(text, update + 13);
    if (exit != relative(text, update + 26) || exit < entry + 77 ||
        static_cast<uint64_t>(exit) >= text.size())
        return std::nullopt;
    const auto end = static_cast<size_t>(exit);
    if (!bytes(text, end, {0x48, 0x83, 0xc4, 0x38, 0xc3}) ||
        !bytes(text, end - 44,
            {0x48, 0x8b, 0x5c, 0x24, 0x40, 0x48, 0x83, 0xc4, 0x38, 0x48, 0xff, 0x25}) ||
        !bytes(text, end - 21,
            {0x48, 0x8b, 0x5c, 0x24, 0x40, 0x48, 0x83, 0xc4, 0x38, 0x48, 0xff, 0x25}) ||
        relative(text, end - 32) != relative(text, end - 9))
        return std::nullopt;

    // Both layouts of the timer display finish by advancing the same clock.
    // Other menu scenes also call that clock, so return its selection context.
    std::optional<size_t> tick;
    size_t count = 0;
    for (size_t p = update; p + 14 <= end; ++p) {
        if (!bytes(text, p, {0x48, 0x8b, 0x5c, 0x24, 0x40, 0x48, 0x83, 0xc4, 0x38, 0xe9}))
            continue;
        const auto clock = relative(text, p + 10);
        if (clock < 0 || static_cast<uint64_t>(clock) >= text.size())
            return std::nullopt;
        const auto dest = static_cast<size_t>(clock);
        if (tick && *tick != dest)
            return std::nullopt;
        tick = dest;
        ++count;
    }
    if (count != 2 || !bytes(text, *tick, {0x48, 0x83, 0xec, 0x38, 0xb9, 1, 0, 0, 0, 0xff, 0x15}) ||
        !bytes(text, *tick + 15, {0x84, 0xc0, 0x0f, 0x85}))
        return std::nullopt;
    const auto pane = legacy_active_pane(text, pos);
    if (!pane)
        return std::nullopt;
    return Target{update, -1, *tick, pos + 23, *pane};
}
} // namespace select_timer::pattern

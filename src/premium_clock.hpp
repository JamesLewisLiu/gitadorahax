#pragma once

namespace premium_history {
// The game owns the clock. Its unpaused frame update subtracts one tick
// before updating both displays. Only compensate on the ascending half.
class ClockCycle {
    static constexpr int low = 30 * 60;
    static constexpr int high = 15 * 60 * 60;
    bool rising = false;

public:
    void reset() { rising = false; }

    void before_tick(int mode, int& ticks, bool paused) {
        if ((mode != 1 && mode != 2) || ticks < low || ticks >= high) {
            // A manual finish can write zero or a short exit countdown. Never
            // revive it. Also keep longer configured starting times intact.
            reset();
            return;
        }
        if (paused) return;
        if (ticks == low) rising = true;
        if (rising) ticks += 2;
    }
};
} // namespace premium_history

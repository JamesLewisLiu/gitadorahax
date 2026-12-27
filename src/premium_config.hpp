#pragma once

#include "premium_history.hpp"
#include <filesystem>

namespace premium_config {
struct Settings {
    bool enabled = true;
    bool cycle_timer = true;
    unsigned max_stages = premium_history::max_rounds;
};

Settings read(const std::filesystem::path& ini);
Settings load();
}

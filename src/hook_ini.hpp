#pragma once

#include <filesystem>

namespace hook_ini {
std::filesystem::path path();
bool playlog_enabled(const std::filesystem::path& ini);
} // namespace hook_ini

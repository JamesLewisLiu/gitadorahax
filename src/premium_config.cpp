#include "premium_config.hpp"
#include "hook_ini.hpp"
#include <windows.h>
#include <stdexcept>
#include <string_view>

namespace premium_config {
namespace {
unsigned number(const std::filesystem::path& ini, const wchar_t* name, unsigned fallback) {
    wchar_t text[32]{};
    const auto size = GetPrivateProfileStringW(L"premium_free", name, L"", text, 32, ini.c_str());
    if (size == 0) return fallback;
    if (size == 31) throw std::runtime_error("[premium_free] value too long");
    unsigned value = 0;
    for (wchar_t c : std::wstring_view(text, size)) {
        if (c < L'0' || c > L'9' || value > premium_history::max_rounds)
            throw std::runtime_error("invalid [premium_free] numeric setting");
        value = value * 10 + (c - L'0');
    }
    return value;
}
}

Settings read(const std::filesystem::path& ini) {
    Settings settings;
    const auto enabled = number(ini, L"enabled", 1);
    if (enabled > 1) throw std::runtime_error("[premium_free] enabled must be 0 or 1");
    settings.enabled = enabled != 0;
    if (settings.enabled) {
        const auto cycle = number(ini, L"cycle_timer", 1);
        if (cycle > 1) throw std::runtime_error("[premium_free] cycle_timer must be 0 or 1");
        settings.cycle_timer = cycle != 0;
        settings.max_stages = number(ini, L"max_stages", premium_history::max_rounds);
        if (!settings.max_stages || settings.max_stages > premium_history::max_rounds)
            throw std::runtime_error("[premium_free] max_stages must be between 1 and 64");
    }
    return settings;
}

Settings load() {
    return read(hook_ini::path());
}
}

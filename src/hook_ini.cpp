#include "hook_ini.hpp"

#include <windows.h>

#include <stdexcept>
#include <string_view>

namespace hook_ini {
// Both DLL variants share the INI next to the loaded module, not the process CWD.
std::filesystem::path path() {
    HMODULE module{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&path), &module))
        throw std::runtime_error("cannot locate the hook module");
    std::wstring filename(32768, L'\0');
    const auto length = GetModuleFileNameW(module, filename.data(), static_cast<DWORD>(filename.size()));
    if (!length || length >= filename.size())
        throw std::runtime_error("cannot locate gitadorahax.ini");
    filename.resize(length);
    return std::filesystem::path(filename).parent_path() / L"gitadorahax.ini";
}

bool playlog_enabled(const std::filesystem::path& ini) {
    // A missing key keeps the original recorder default. Do not treat a typo as consent.
    wchar_t text[8]{};
    auto size = GetPrivateProfileStringW(L"playlog", L"enabled", L"\x01", text, 8, ini.c_str());
    // Do not re-enable recording for players who opted out before the rename.
    if (size == 1 && text[0] == L'\x01')
        size = GetPrivateProfileStringW(L"note_log", L"enabled", L"1", text, 8, ini.c_str());
    const std::wstring_view value(text, size);
    if (value != L"0" && value != L"1")
        throw std::runtime_error("[playlog] enabled must be 0 or 1");
    return value == L"1";
}
} // namespace hook_ini

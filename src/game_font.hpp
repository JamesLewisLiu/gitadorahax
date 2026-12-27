#pragma once

#include <windows.h>

namespace game_font {
class PrivateFont {
    static constexpr auto file = L"data/product/font/dfgotp5_ver3.ttc";
    bool loaded = AddFontResourceExW(file, FR_PRIVATE, nullptr) != 0;

  public:
    PrivateFont() = default;
    PrivateFont(const PrivateFont&) = delete;
    PrivateFont& operator=(const PrivateFont&) = delete;
    ~PrivateFont() {
        if (loaded)
            RemoveFontResourceExW(file, FR_PRIVATE, nullptr);
    }
    const wchar_t* face() const { return loaded ? L"DFPGothicP-W5" : L"Yu Gothic UI"; }
    bool available() const { return loaded; }
};
} // namespace game_font

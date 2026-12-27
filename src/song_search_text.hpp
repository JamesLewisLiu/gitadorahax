#pragma once

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <string_view>

namespace song_search {
// SEARCH runs in the Subscreen coordinate system, including the top inset.
enum class TextStyle { artist, label, title, input, heading, key, count };
const std::filesystem::path& product_path();
std::string_view font_status();

class TextLayer {
    HDC dc{};
    HBITMAP mask{};
    HGDIOBJ previous{};
    std::uint8_t* bits{};

  public:
    TextLayer();
    ~TextLayer();
    TextLayer(const TextLayer&)            = delete;
    TextLayer& operator=(const TextLayer&) = delete;

    // Return the width of the actual displayed run (including glyph fallback).
    int draw(std::uint8_t* pixels, RECT box, std::wstring_view value, TextStyle type,
        COLORREF color, UINT align = DT_CENTER, bool keep_end = false);
};
} // namespace song_search

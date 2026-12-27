#include "song_search_layer.hpp"
#include "song_search_text.hpp"
#include "3rd_party/md5.h"

#include <algorithm>
#include <fstream>

namespace song_search {
namespace {
using Byte = std::uint8_t;
constexpr auto purple = RGB(38, 9, 132), orange = RGB(255, 110, 0), white = RGB(255, 255, 255),
               dark = RGB(25, 21, 47), grey = RGB(198, 195, 228);

// M32-007 afp_select_music_10_s.ifs, tex/mus_s_*. Read only the seven
// original ARGB sprites. No game graphics are distributed with the DLL.
enum Sprite { small_key, medium_key, large_key, search_bar, search_btn, search_text, close_btn };
struct Source { int width, height, offset, length; const char* hash; };
constexpr Source sprites[] = {
    {76, 66, 9565920, 3419, "b1a6a836092e97e12188ba03546bc918"},
    {92, 66, 9522128, 4090, "21ff3be0a6b31ba1b8e25759539fd527"},
    {152, 66, 9334624, 5794, "82018a72ea5b8d43d018e3113dfff54f"},
    {688, 66, 7402064, 23384, "e7d93d09fadbad13f789fca51de449a5"},
    {96, 56, 9526224, 3892, "16e9671e39f65838ed2b16f80b6d193b"},
    {60, 32, 9649280, 2017, "ef86457a256ce6a04c3c793a6b86fe3a"},
    {86, 110, 9303840, 6387, "dc724d0dc0a958858fc3169e90f693a1"},
};
using Skin = std::array<std::vector<Byte>, std::size(sprites)>;

// The AFP and TEXBIN use different LZ formats. Decode the verified
// AVSLZ members locally so the draw path never calls the game's filesystem.
std::vector<Byte> decode(const std::vector<Byte>& src, size_t size) {
    std::vector<Byte> result;
    result.reserve(size);
    size_t i = 8;
    while (i < src.size() && result.size() < size) {
        unsigned flags = src[i++];
        for (int j = 0; j < 8 && i < src.size() && result.size() < size; ++j, flags >>= 1) {
            if (flags & 1) { result.push_back(src[i++]); continue; }
            if (i + 2 > src.size()) return {};
            const unsigned code = (unsigned(src[i]) << 8) | src[i + 1];
            i += 2;
            const unsigned distance = code >> 4, length = (code & 15) + 3;
            if (!distance || length > size - result.size()) return {};
            for (unsigned k = 0; k < length; ++k)
                result.push_back(distance > result.size() ? 0 : result[result.size() - distance]);
        }
    }
    return result;
}

Skin load_skin() {
    std::ifstream file(product_path() / L"afp/afp_select_music_10_s.ifs", std::ios::binary);
    Skin result;
    for (size_t i = 0; i < result.size(); ++i) {
        const auto& item = sprites[i];
        std::vector<Byte> bytes(item.length);
        file.seekg(item.offset);
        if (!file.read(reinterpret_cast<char*>(bytes.data()), item.length) ||
            MD5()(bytes.data(), bytes.size()) != item.hash) return {};
        const size_t size = item.width * item.height * 4;
        result[i] = decode(bytes, size);
        if (result[i].size() != size) return {};
    }
    return result;
}

struct Canvas {
    std::uint32_t* pixels;

    // Write opaque BGRA straight to the frame consumed by D3D9. Sprites and
    // glyphs blend only RGB, so no full-screen copy or alpha pass is needed.
    void box(RECT rect, COLORREF color) {
        if (rect.left < 0 || rect.right > screen_width || rect.top < top || rect.bottom > bottom ||
            rect.left >= rect.right || rect.top >= rect.bottom) return;
        const auto bgra = 0xff000000u | RGB(GetBValue(color), GetGValue(color), GetRValue(color));
        for (int y = rect.top; y < rect.bottom; ++y)
            std::fill_n(pixels + (y - top) * screen_width + rect.left, rect.right - rect.left, bgra);
    }
    void outline(RECT r, COLORREF color) {
        box({r.left, r.top, r.right, r.top + 1}, color);
        box({r.left, r.bottom - 1, r.right, r.bottom}, color);
        box({r.left, r.top, r.left + 1, r.bottom}, color);
        box({r.right - 1, r.top, r.right, r.bottom}, color);
    }
    int text(RECT rect, std::wstring_view value, TextStyle type, COLORREF color,
             UINT align = DT_CENTER, bool keep_end = false) {
        static thread_local TextLayer lettering;
        return lettering.draw(reinterpret_cast<Byte*>(pixels), rect, value, type, color, align, keep_end);
    }
    void sprite(const Skin& skin, Sprite index, int x, int y) {
        const auto& s = sprites[index];
        if (x < 0 || y < top || x + s.width > screen_width || y + s.height > bottom) return;
        const Byte* src = skin[index].data();
        for (int j = 0; j < s.height; ++j) {
            Byte* dest = reinterpret_cast<Byte*>(pixels + (y - top + j) * screen_width + x);
            for (int i = 0; i < s.width; ++i, dest += 4, src += 4) {
                for (int c = 0; c < 3; ++c)
                    dest[c] = Byte((src[c] * src[3] + dest[c] * (255 - src[3]) + 127) / 255);
            }
        }
    }
};

constexpr auto keyboard_bg = RGB(40, 37, 57);

void draw_key(Canvas& c, const Skin& skin, Key key, int keyboard, bool held) {
    auto [box, code] = key;
    const bool original = !skin.front().empty();
    if (original) {
        const bool button = code == accept || code == dismiss;
        if (!button) {
            // A pressed key replaces the normal label, including its antialiasing.
            if (held) c.box(box, keyboard_bg);
            const auto sprite = code == layout ? medium_key : code == erase ? large_key : small_key;
            c.sprite(skin, sprite, box.left, box.top);
        } else if (!held) {
            c.sprite(skin, code == accept ? search_btn : close_btn, box.left, box.top);
            if (code == accept) c.sprite(skin, search_text, 619, keyboard_y + 23);
        }
        if (held)
            c.outline({box.left+3, box.top+3, box.right-4, box.bottom-4}, orange);
        if (button) return;
    } else c.box(box, held || code == accept ? orange : white);
    wchar_t letter[]{wchar_t(code), 0};
    const wchar_t* label = letter;
    auto font = TextStyle::key;
    switch (code) {
        case layout: label = keyboard == 0 ? L"かな" : keyboard == 1 ? L"記号" : L"ABC"; font = TextStyle::title; break;
        case erase: label = L"Backspace"; font = TextStyle::label; break;
        case clear: label = L"CLR"; font = TextStyle::label; break;
        case dismiss: label = L"CLOSE"; font = TextStyle::label; break;
        case accept: label = L"検索"; font = TextStyle::title; break;
        case L' ': label = L"空白"; font = TextStyle::label; break;
    }
    box.bottom -= 5;
    box.right -= 4;
    c.text(box, label, font, held && original ? orange : held || code == accept ? white : purple);
}

void draw_keyboard(Canvas& c, Panel& p) {
    static const Skin skin = load_skin();
    auto* start = c.pixels + (keyboard_y - top) * screen_width;
    // The cached layout excludes the query, caret and pressed-key highlights.
    constexpr auto count = (bottom - keyboard_y) * screen_width;
    if (p.keyboard_pixels.size() == count) {
        std::copy_n(p.keyboard_pixels.data(), count, start);
    } else {
        c.box({0, keyboard_y, screen_width, bottom}, keyboard_bg);
        if (skin.front().empty()) c.box({13, keyboard_y+6, 701, keyboard_y+72}, purple);
        else c.sprite(skin, search_bar, 13, keyboard_y + 6);
        for (const auto& key : p.keys) draw_key(c, skin, key, p.keyboard, false);
        p.keyboard_pixels.assign(start, start + count);
    }
    if (p.pressed) {
        for (const auto& key : p.keys)
            if (key.code == p.pressed) draw_key(c, skin, key, p.keyboard, true);
    }
    RECT bar{86, keyboard_y + 6, 590, keyboard_y + 70};
    if (p.query.empty()) c.text(bar, L"Title, artist or music ID", TextStyle::input, grey, DT_LEFT);
    else {
        bar.right = bar.left + 490;
        const auto width = c.text(bar, p.query, TextStyle::input, white, DT_LEFT, true);
        c.box({bar.left + width + 3, bar.top + 15, bar.left + width + 6, bar.bottom - 14}, orange);
    }
}
} // namespace

std::shared_ptr<Frame> paint(Panel& p) {
    // Each frame is immutable after publication. Both halves are completely
    // initialized below, even when the AFP skin is unavailable.
    auto frame = std::make_shared_for_overwrite<Frame>();
    frame->request = p.request;
    Canvas c{frame->pixels.data()};
    c.box({0, row_y, screen_width, keyboard_y}, dark);
    c.box({0, top, screen_width, row_y}, purple);
    c.box({0, top, screen_width, top+4}, orange);
    c.text({22, top+3, 372, row_y}, L"SEARCH", TextStyle::heading, white, DT_LEFT);
    c.text({376, top+3, 776, row_y}, std::to_wstring(p.results.size()) + (p.results.size()==1 ? L" song" : L" songs"), TextStyle::label, white, DT_RIGHT);
    for (int i = 0; i < rows_per_page; ++i) {
        int n = p.page * rows_per_page + i;
        if (n >= int(p.results.size())) break;
        int y = row_y + i * row_height;
        const auto& song = (*p.request->songs)[p.results[n]];
        const bool selected = p.selected == n;
        c.box({12, y+3, 788, y+78}, selected ? RGB(255, 236, 187) : RGB(246, 246, 253));
        c.box({12, y+3, 20, y+78}, selected ? orange : RGB(129, 103, 221));
        c.text({34, y+4, 644, y+47}, song.title, TextStyle::title, dark, DT_LEFT);
        c.text({34, y+43, 644, y+76}, song.artist, TextStyle::artist, RGB(81, 76, 111), DT_LEFT);
        c.text({650, y+3, 749, y+78}, song.number, TextStyle::label, purple, DT_RIGHT);
        c.text({749, y+3, 784, y+78}, L"〉", TextStyle::title, selected ? RGB(185, 75, 0) : purple);
    }
    if (p.results.empty()) {
        c.text({0, 275, 800, 345}, L"No matches", TextStyle::heading, white);
        c.text({0, 344, 800, 400}, L"Try a different title, artist or ID.", TextStyle::label, grey);
    }
    const int pages = (int(p.results.size()) + rows_per_page - 1) / rows_per_page;
    c.box({14, 560, 244, 624}, p.page ? purple : RGB(53, 49, 76));
    c.box({556, 560, 786, 624}, p.page + 1 < pages ? purple : RGB(53, 49, 76));
    c.text({14, 560, 244, 624}, L"←  Prev", TextStyle::title, p.page ? white : grey);
    c.text({556, 560, 786, 624}, L"Next  →", TextStyle::title, p.page + 1 < pages ? white : grey);
    c.text({244, 560, 556, 624}, std::to_wstring(pages ? p.page+1 : 0) + L" / " + std::to_wstring(pages), TextStyle::label, white);
    draw_keyboard(c, p);
    return frame;
}
} // namespace song_search

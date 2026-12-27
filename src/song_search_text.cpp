#include "song_search_text.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include "3rd_party/md5.h"

#include "song_search_layer.hpp"

namespace song_search {
const std::filesystem::path& product_path() {
    // Locate the selected installation even when the launcher uses another CWD.
    static const auto path = [] {
        namespace fs = std::filesystem;
        if (const auto game = GetModuleHandleW(L"gdxg.dll")) {
            std::wstring file(32768, L'\0');
            const auto n = GetModuleFileNameW(game, file.data(), DWORD(file.size()));
            if (n && n < file.size()) {
                file.resize(n);
                auto dir = fs::path(file).parent_path();
                if (!_wcsicmp(dir.filename().c_str(), L"modules"))
                    dir = dir.parent_path();
                std::error_code ec;
                auto product = dir / L"data/product";
                if (fs::is_directory(product, ec))
                    return product;
            }
        }
        return fs::path(L"data/product");
    }();
    return path;
}

namespace {
// BM2DXFontLoader (007 DD8E0/DD560/DDA90) uses actual Japanese faces,
// outline paths and a 4x mask. No desktop smoothing or synthetic bold.
constexpr int scale = 4, pad = 3, cell = 64, stride = cell * scale / 8;
struct Face {
    const wchar_t* file;
    const wchar_t* family;
    const char* name;
    const char* file_hash;
    const char* metrics_hash;
};
constexpr Face faces[] = {
    {L"dfhsg5.ttc", L"DFGHSGothic-W5", "DFGHSGothic-W5", "b56276e9931b6dc5b4879c0a3ac91706",
        "28c8c1f24a6e767863e90ec31bbb5baa"},
    {L"dfhsg7.ttc", L"DFGHSGothic-W7", "DFGHSGothic-W7", "50bc60f5c5c643e9329ae1c313c12cd2",
        "c2c23d00f35ae11ce4f2b0ac6f671924"},
    {L"dfgotp5_ver3.ttc", L"DFPGothicP-W5", "DFPGothicP-W5", "6ca1e84bdef79a1d890e9f85fdcc0454",
        "d730ce2dcfcbcf23425ce2fc7677db76"},
};
struct Size {
    int height;
    bool strong;
};
constexpr Size sizes[] = {
    {21, false}, // artist
    {23, false}, // labels and counters
    {28, true},  // titles
    {30, false}, // query and placeholder
    {34, true},  // heading
    {34, true},  // keycaps
};
static_assert(std::size(sizes) == size_t(TextStyle::count));

HFONT make_font(
    int height, const Face* face, const wchar_t* fallback = L"Yu Gothic UI", bool strong = false) {
    return CreateFontW(height * scale, 0, 0, 0, strong ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE,
        face ? SHIFTJIS_CHARSET : DEFAULT_CHARSET, OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS,
        PROOF_QUALITY, DEFAULT_PITCH, face ? face->family : fallback);
}

bool matches_face(HDC dc, HFONT font, const Face& face) {
    // A valid HFONT can silently be a Windows substitute. Check the selected
    // TTC face, not just the filename: the advances differ between DF/DFP/DFG.
    constexpr DWORD hmtx = 0x78746d68;
    std::array<std::uint8_t, 36000> table;
    const auto old = SelectObject(dc, font);
    if (!old || old == HGDI_ERROR)
        return false;
    const auto n  = GetFontData(dc, hmtx, 0, nullptr, 0);
    const bool ok = GetTextCharset(dc) == SHIFTJIS_CHARSET && n && n <= table.size() &&
                    GetFontData(dc, hmtx, 0, table.data(), n) == n;
    SelectObject(dc, old);
    return ok && MD5()(table.data(), n) == face.metrics_hash;
}

HANDLE load_face(const Face& face) {
    std::ifstream input(product_path() / L"font" / face.file, std::ios::binary | std::ios::ate);
    const auto length = input.tellg();
    if (length <= 0 || length > 4 * 1024 * 1024)
        return nullptr;
    std::vector<std::uint8_t> bytes(static_cast<size_t>(length));
    if (!input.seekg(0).read(reinterpret_cast<char*>(bytes.data()), length) ||
        MD5()(bytes.data(), bytes.size()) != face.file_hash)
        return nullptr;
    DWORD count{};
    return AddFontMemResourceEx(bytes.data(), DWORD(bytes.size()), nullptr, &count);
}

struct Fonts {
    struct Pair {
        HFONT primary{};
        std::array<HFONT, 3> fallback{};
    };
    std::array<Pair, std::size(sizes)> handles{};
    std::array<HANDLE, std::size(faces)> resources{};
    std::string status;

    Fonts() {
        const std::unique_ptr<std::remove_pointer_t<HDC>, decltype(&DeleteDC)> test(
            CreateCompatibleDC(nullptr), DeleteDC);
        if (!test)
            throw std::runtime_error("SEARCH: font probe unavailable");
        HDC dc = test.get();
        std::array<bool, std::size(faces)> attempted{};
        for (size_t i = 0; i < handles.size(); ++i) {
            auto& pair         = handles[i];
            const auto style   = sizes[i];
            pair.fallback      = {make_font(style.height, nullptr, L"Yu Gothic UI", style.strong),
                make_font(style.height, nullptr, L"Microsoft YaHei UI", style.strong),
                make_font(style.height, nullptr, L"Malgun Gothic", style.strong)};
            const char* actual = "system fallback";
            for (int index : {int(style.strong), int(!style.strong), 2}) {
                const auto& face = faces[index];
                // Prefer the face already registered by the game's 1CAB80.
                // Otherwise register our own memory copy once, never system-wide.
                for (;;) {
                    const auto font = make_font(style.height, &face);
                    if (font && matches_face(dc, font, face)) {
                        pair.primary = font;
                        actual       = face.name;
                        break;
                    }
                    if (font)
                        DeleteObject(font);
                    if (attempted[index])
                        break;
                    attempted[index] = true;
                    resources[index] = load_face(face);
                    if (!resources[index])
                        break;
                }
                if (pair.primary)
                    break;
            }
            if (i == size_t(TextStyle::artist))
                status = std::string("body=") + actual;
            if (i == size_t(TextStyle::title))
                status += std::string(", titles=") + actual;
            if (i == size_t(TextStyle::key))
                status += std::string(", keys=") + actual;
        }
    }
    ~Fonts() {
        for (auto pair : handles) {
            if (pair.primary)
                DeleteObject(pair.primary);
            for (auto font : pair.fallback)
                if (font)
                    DeleteObject(font);
        }
        for (auto resource : resources)
            if (resource)
                RemoveFontMemResourceEx(resource);
    }
};
const Fonts& fonts() {
    static const Fonts bank;
    return bank;
}

// Cache only individual glyph masks, never the search string. The panel is
// repainted on input/selection changes, and shares the game's render thread.
struct Glyph {
    int advance{};
    std::vector<std::uint8_t> alpha;
};

bool covers(HDC dc, HFONT font, wchar_t ch) {
    if (!font || !SelectObject(dc, font))
        return false;
    WORD id{};
    // Some Japanese TTCs map unsupported characters to glyph 0 instead of FFFF.
    return GetGlyphIndicesW(dc, &ch, 1, &id, GGI_MARK_NONEXISTING_GLYPHS) == 1 && id != 0 &&
           id != 0xffff;
}

Glyph raster(HDC dc, std::uint8_t* bits, std::wstring_view letter, TextStyle style) {
    const auto& pair = fonts().handles[size_t(style)];
    const int height = sizes[size_t(style)].height;
    // Compose U+3094 from the game font's う and spacing dakuten. The input
    // and search term stay untouched; only this glyph uses decomposition.
    const bool voiced = letter == L"ゔ" && !covers(dc, pair.primary, L'ゔ') &&
                        covers(dc, pair.primary, L'う') && covers(dc, pair.primary, L'゛');
    if (voiced)
        letter = L"う";
    HFONT face = pair.primary;
    if (letter.size() != 1 || !covers(dc, face, letter.front())) {
        face = nullptr;
        for (auto candidate : pair.fallback) {
            if (candidate && (letter.size() != 1 || covers(dc, candidate, letter.front()))) {
                face = candidate;
                break;
            }
        }
    }
    if (!face) {
        // An unsupported pasted character must not close the entire panel.
        face   = pair.primary ? pair.primary : pair.fallback.front();
        letter = L"?";
    }
    if (!face || !SelectObject(dc, face))
        throw std::runtime_error("SEARCH: no usable font");
    SIZE size{};
    if (!GetTextExtentPoint32W(dc, letter.data(), int(letter.size()), &size))
        throw std::runtime_error("SEARCH: glyph advance unavailable");
    Glyph glyph;
    glyph.advance  = std::clamp((int(size.cx) + scale / 2) / scale, 1, cell - 2 * pad);
    const int mark = glyph.advance * scale - height / 2;
    if (voiced)
        glyph.advance = std::min(glyph.advance + height / 4, cell - 2 * pad);
    std::memset(bits, 0, stride * scale * cell);
    if (!BeginPath(dc))
        throw std::runtime_error("SEARCH: glyph path unavailable");
    if (!TextOutW(dc, pad * scale, pad * scale, letter.data(), int(letter.size())) ||
        (voiced && !TextOutW(dc, pad * scale + mark, pad * scale, L"゛", 1))) {
        AbortPath(dc);
        throw std::runtime_error("SEARCH: glyph outline unavailable");
    }
    if (!EndPath(dc) || !FillPath(dc))
        throw std::runtime_error("SEARCH: glyph mask unavailable");
    GdiFlush();
    // A 4x4 box filter preserves coverage independently of Windows text smoothing.
    static_assert(scale == 4 && cell % 8 == 0);
    const int width = glyph.advance + 2 * pad;
    glyph.alpha.resize(width * (height + 2 * pad));
    for (int y = 0; y < height + 2 * pad; ++y) {
        const auto* src = bits + y * scale * stride;
        for (int x = 0; x < width; ++x) {
            const unsigned shift = x % 2 ? 0 : 4;
            unsigned coverage    = 0;
            for (int j = 0; j < scale; ++j)
                coverage += std::popcount((src[j * stride + x / 2] >> shift) & 15u);
            glyph.alpha[y * width + x] = std::uint8_t(coverage);
        }
    }
    return glyph;
}
} // namespace

std::string_view font_status() { return fonts().status; }

TextLayer::TextLayer() {
    struct BitmapInfo {
        BITMAPINFOHEADER header;
        RGBQUAD palette[2];
    } info{{sizeof(BITMAPINFOHEADER), cell * scale, -cell * scale, 1, 1, BI_RGB},
        {{0, 0, 0, 0}, {255, 255, 255, 0}}};
    dc = CreateCompatibleDC(nullptr);
    if (!dc)
        return;
    mask = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&info), DIB_RGB_COLORS,
        reinterpret_cast<void**>(&bits), nullptr, 0);
    if (!mask)
        return;
    previous = SelectObject(dc, mask);
    SelectObject(dc, GetStockObject(WHITE_BRUSH));
    SetTextColor(dc, RGB(255, 255, 255));
    SetBkMode(dc, TRANSPARENT);
}
TextLayer::~TextLayer() {
    if (previous)
        SelectObject(dc, previous);
    if (dc)
        DeleteDC(dc);
    if (mask)
        DeleteObject(mask);
}

int TextLayer::draw(std::uint8_t* pixels, RECT box, std::wstring_view value, TextStyle type,
    COLORREF color, UINT align, bool keep_end) {
    if (value.empty())
        return 0;
    const int width = box.right - box.left, height = box.bottom - box.top;
    if (!bits || !previous || previous == HGDI_ERROR || box.left < 0 || box.right > screen_width ||
        box.top < top || box.bottom > bottom || width <= 0 || height <= 0)
        throw std::runtime_error("search text surface unavailable");
    static thread_local std::unordered_map<std::uint64_t, Glyph> cache;
    // Clear between runs only; rehashing never invalidates element pointers.
    if (cache.size() >= 2048)
        cache.clear();
    const auto get = [&](std::wstring_view ch) -> const Glyph* {
        const auto key = (std::uint64_t(type) << 32) | (std::uint64_t(ch.front()) << 16) |
                         (ch.size() == 2 ? ch[1] : 0);
        if (auto it = cache.find(key); it != cache.end())
            return &it->second;
        return &cache.emplace(key, raster(dc, bits, ch, type)).first->second;
    };
    // Centering, ellipsis and caret placement all use the actual glyph advances.
    std::vector<const Glyph*> letters;
    letters.reserve(std::min<size_t>(value.size(), 128));
    int length = 0;
    while (!value.empty()) {
        const int n =
            IS_HIGH_SURROGATE(value[0]) && value.size() > 1 && IS_LOW_SURROGATE(value[1]) ? 2 : 1;
        const auto* g = get(value.substr(0, n));
        if (!keep_end && length + g->advance > width) {
            const auto* dots = get(L"…");
            while (!letters.empty() && length + dots->advance > width) {
                length -= letters.back()->advance;
                letters.pop_back();
            }
            letters.push_back(dots);
            length += dots->advance;
            break;
        }
        letters.push_back(g);
        length += g->advance;
        value.remove_prefix(n);
    }
    size_t first = 0;
    while (length > width && first < letters.size())
        length -= letters[first++]->advance;
    const int em    = sizes[size_t(type)].height;
    const int y0    = box.top + (height - em) / 2 - pad;
    int x0          = box.left +
                      (align == DT_LEFT       ? 0
                          : align == DT_RIGHT ? width - length
                                              : (width - length) / 2) -
                      pad;
    const int ink[] = {GetBValue(color), GetGValue(color), GetRValue(color)};
    for (size_t i = first; i < letters.size(); ++i) {
        const auto& glyph = *letters[i];
        const int pitch   = glyph.advance + 2 * pad;
        const int stop    = std::min<int>(box.right, x0 + pitch);
        for (int y = std::max<int>(box.top, y0); y < std::min<int>(box.bottom, y0 + em + 2 * pad);
            ++y) {
            auto* row         = pixels + 4 * (y - top) * screen_width;
            const auto* alpha = glyph.alpha.data() + (y - y0) * pitch;
            for (int x = std::max<int>(box.left, x0); x < stop; ++x) {
                const unsigned coverage = alpha[x - x0];
                if (!coverage)
                    continue;
                for (int c = 0; c < 3; ++c) {
                    auto& v = row[4 * x + c];
                    v       = std::uint8_t((ink[c] * coverage + v * (16 - coverage) + 8) / 16);
                }
            }
        }
        x0 += glyph.advance;
    }
    return length;
}
} // namespace song_search

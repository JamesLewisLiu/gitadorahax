#include "song_search.hpp"

#include <windows.h>
#include <algorithm>
#include <cwctype>
#include <numeric>
#include <utility>

namespace song_search {
namespace {
std::wstring wide(std::string_view text) {
    if (text.empty() || text.size() > 4096) return {};
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), nullptr, 0);
    std::wstring result(n, 0);
    if (n) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), result.data(), n);
    return result;
}

std::wstring fold(std::wstring_view text) {
    if (text.empty()) return {};
    // Fold half-width kana, katakana and full-width ASCII without changing display text.
    constexpr auto flags = LCMAP_HIRAGANA | LCMAP_FULLWIDTH | LCMAP_LOWERCASE;
    int size = LCMapStringEx(L"ja-JP", flags, text.data(), int(text.size()), nullptr, 0, nullptr, nullptr, 0);
    std::wstring out(size, 0);
    if (!size || !LCMapStringEx(L"ja-JP", flags, text.data(), int(text.size()), out.data(), size, nullptr, nullptr, 0))
        out.assign(text);
    for (auto& c : out) {
        if (c >= 0xff01 && c <= 0xff5e) c -= 0xfee0;
        if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
        if (c == 0x3000 || std::iswspace(c)) c = L' ';
    }
    return out;
}
}

Song song(int id, std::string_view title, std::string_view artist,
          std::string_view title_ascii, std::string_view artist_ascii) {
    Song entry{};
    entry.id = id;
    entry.number = std::to_wstring(id);
    entry.title = wide(title.empty() ? title_ascii : title);
    entry.artist = wide(artist.empty() ? artist_ascii : artist);
    if (entry.title.empty()) entry.title = L"#" + entry.number;
    entry.title_key = fold(entry.title) + L'\n' + fold(wide(title_ascii));
    entry.artist_key = fold(entry.artist) + L'\n' + fold(wide(artist_ascii));
    return entry;
}

std::vector<size_t> matches(const Catalog& songs, std::wstring_view query,
                            const Availability* available) {
    const auto key = fold(query);
    struct Term { std::wstring_view text, number; };
    std::vector<Term> terms;
    for (auto i = key.find_first_not_of(L' '); i != key.npos;) {
        const auto end = key.find(L' ', i);
        const auto text = std::wstring_view(key).substr(i, end - i);
        auto number = text;
        if (number.starts_with(L'#')) number.remove_prefix(1);
        while (number.size() > 1 && number.front() == L'0') number.remove_prefix(1);
        terms.push_back({text, number});
        if (end == key.npos) break;
        i = key.find_first_not_of(L' ', end);
    }
    const auto allowed = [available](int id) {
        return !available || (unsigned(id) < available->size() && (*available)[id]);
    };
    if (terms.empty()) {
        std::vector<size_t> result;
        result.reserve(songs.size());
        for (size_t i = 0; i < songs.size(); ++i)
            if (allowed(songs[i].id)) result.push_back(i);
        return result;
    }

    // Every term contributes 0..4. Stable counting sort preserves catalog
    // order on equal scores, including exact numbers and whole-title hits.
    std::vector<size_t> offsets(4 * terms.size() + 1);
    std::vector<std::pair<size_t, size_t>> ranked;
    ranked.reserve(songs.size());
    for (size_t i = 0; i < songs.size(); ++i) {
        const auto& entry = songs[i];
        if (!allowed(entry.id)) continue;
        size_t rank = 0;
        bool found = true;
        for (auto [term, number] : terms) {
            if (entry.number == number) continue;
            const auto pos = entry.title_key.find(term);
            if (pos != std::wstring::npos) rank += pos == 0 ? 1 : 2;
            else if (entry.artist_key.contains(term)) rank += 3;
            else if (!number.empty() && entry.number.starts_with(number)) rank += 4;
            else { found = false; break; }
        }
        if (!found) continue;
        if (rank && entry.title_key.size() > key.size() && entry.title_key[key.size()] == L'\n' &&
            entry.title_key.starts_with(key))
            rank = 0;
        ++offsets[rank];
        ranked.emplace_back(rank, i);
    }
    std::exclusive_scan(offsets.begin(), offsets.end(), offsets.begin(), size_t{0});
    std::vector<size_t> result(ranked.size());
    for (auto [rank, i] : ranked) result[offsets[rank]++] = i;
    return result;
}

std::optional<Target> resolve(const View& list, int id, Excluded excluded, bool all_only) {
    constexpr int all_music = 9;
    if (id < 0 || unsigned(list.category_index) >= list.categories.size() ||
        unsigned(list.cursor) >= list.visible.size()) return {};
    for (int i : list.visible)
        if (unsigned(i) >= list.rows.size()) return {};
    const int current = list.categories[list.category_index];
    if (!all_only) {
        // Prefer the current song/level, then any matching row in the open folder.
        const auto selected = list.visible[list.cursor];
        if (list.rows[selected].music() && list.rows[selected].id == id)
            return Target{list.category_index, list.folder, selected};
        for (int i : list.visible)
            if (list.rows[i].music() && list.rows[i].id == id)
                return Target{list.category_index, list.folder, i};
    }
    std::vector<int> candidates;
    for (size_t i = 0; i < list.rows.size(); ++i)
        if (list.rows[i].music() && list.rows[i].id == id) candidates.push_back(int(i));
    if (candidates.empty()) return {};
    // The native list contains the category's enabled folder headers even
    // while a different folder is expanded. Test only this song's rows using
    // the same predicate as the game, including per-difficulty LEVEL rows.
    if (!all_only && current != all_music && excluded) {
        for (int i : list.visible) {
            const auto& header = list.rows[i];
            const auto folder = header.id;
            if (header.type != 3 || !header.enabled || folder <= 0 || folder == list.folder ||
                unsigned(folder) >= list.enabled_folders.size() || !list.enabled_folders[folder]) continue;
            for (int row : candidates)
                if (!excluded(row, current, folder)) return Target{list.category_index, folder, row};
        }
    }
    const auto all = std::ranges::find(list.categories, all_music);
    if (all != list.categories.end()) {
        for (int i : candidates)
            if (list.rows[i].all_music()) return Target{int(all - list.categories.begin()), 0, i};
    }
    return {};
}
} // namespace song_search

#include "song_search.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>

using namespace song_search;
int main() {
    const Catalog songs = {
        song(920, "Timepiece phase II", "佐々木博史", "TIMEPIECE PHASE II", "HIROFUMI SASAKI"),
        song(1002, "シュガー・ソング", "Example", "SUGAR SONG", "EXAMPLE"),
        song(11725, "紅蓮の焔 (EDIT)", "劇団レコード", "GUREN NO HONOU", "GEKIDAN RECORD"),
        song(0, "I think about you", "Elizabeth Dobbs", "", ""),
    };
    for (auto q : {L"0920", L"#920", L"０９２０", L"timePIECE", L"佐々木 PHASE", L"sasaki phase"})
        assert(matches(songs, q) == std::vector<size_t>{0});
    for (auto q : {L"しゅがー", L"シュガー", L"ｼｭｶﾞｰ", L"SUGAR example"})
        assert(matches(songs, q) == std::vector<size_t>{1});
    assert(matches(songs, L"11725").front() == 2);
    assert(matches(songs, L"紅蓮　edit").front() == 2);
    assert(matches(songs, L"0000").front() == 3);
    assert(matches(songs, L"   ").size() == 4);
    assert(matches(songs, L"not on the list").empty());

    const Catalog sequels = {song(100, "MODEL DD6", "", "", ""), song(101, "MODEL DD", "", "", "")};
    assert(matches(sequels, L"MODEL DD").front() == 1);

    const Catalog ranked = {
        song(42, "A 12", "12", "", ""), song(12, "B", "", "", ""),
        song(123, "Other", "", "", ""), song(23, "12 C", "", "", ""),
        song(24, "12", "", "", ""), song(25, "D", "12", "", ""),
        song(26, "12 E", "", "", ""), song(32768, "12", "", "", ""),
        song(-1, "12", "", "", ""),
    };
    Availability available;
    available.set();
    assert((matches(ranked, L"12", &available) == std::vector<size_t>{1, 4, 3, 6, 0, 5, 2}));
    available.reset(12);
    available.reset(24);
    assert((matches(ranked, L"12 12", &available) == std::vector<size_t>{3, 6, 0, 5, 2}));
    assert((matches(ranked, L"  ", &available) == std::vector<size_t>{0, 2, 3, 5, 6}));
    available.reset();
    assert(matches(ranked, L"", &available).empty() && matches(ranked, L"12", &available).empty());

    std::array<Row, 6> rows{};
    for (int i = 0; i < 6; ++i) {
        rows[i].type = i < 2 ? 3 : 1;
        rows[i].id = i < 2 ? 126 + i : 1000 + i;
        rows[i].enabled = 1;
    }
    std::array<std::int16_t, 3> visible{0, 2, 1};
    std::array<int, 2> categories{7, 9};
    std::array<std::uint8_t, 234> enabled{};
    enabled[126] = enabled[127] = 1;
    View list{rows, visible, categories, enabled, 0, 126, 1};
    auto excluded = +[](int row, int cat, int folder) -> std::uint8_t {
        assert(cat == 7 && folder == 127);
        return row != 3;
    };
    auto pick = [&](int id) { return resolve(list, id, excluded); };
    assert(pick(1002)->folder == 126);
    assert(pick(1003)->folder == 127);
    assert(pick(1004)->category_index == 1 && pick(1004)->folder == 0);
    enabled[127] = 0;
    assert(pick(1003)->category_index == 1);
    rows[3].flags = 0x80;
    assert(!pick(1003));
    rows[4].enabled = 0;
    assert(!pick(1004));
    rows[5].level_variant = 1;
    assert(!pick(1005));
    assert(!pick(9999));
    categories[1] = 8;
    rows[4].enabled = 1;
    assert(!pick(1004));
    visible[1] = -1;
    assert(!pick(1002));
    puts("PASS: search keys, folder priority, fallback and invalid/hidden rows");
}

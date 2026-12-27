// Usage: song_search_native.exe PATH_TO_M32_007_GDXG_DLL. Private mapped
// image, synthetic selection rows. No game, card, renderer or network startup.
#include "song_search.hpp"
#include <windows.h>
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace song_search;
using Byte = std::uint8_t;
template<typename T> T& at(Byte* p, size_t n) { return *reinterpret_cast<T*>(p + n); }

int wmain(int argc, wchar_t** argv) {
    assert(argc == 2);
    auto* base = reinterpret_cast<Byte*>(LoadLibraryExW(argv[1], nullptr, DONT_RESOLVE_DLL_REFERENCES));
    assert(base);
    const auto& pe = at<IMAGE_NT_HEADERS64>(base, at<IMAGE_DOS_HEADER>(base, 0).e_lfanew);
    assert(pe.FileHeader.TimeDateStamp == 0x69435e80 && pe.OptionalHeader.SizeOfImage == 0x35b68000);
    auto exclude = reinterpret_cast<Excluded>(base + 0x330e70);
    auto rebuild = reinterpret_cast<std::int64_t (*)(int)>(base + 0x3db5e0);
    std::vector<Byte> scene(4400000), summaries(32 * 2216), mdb(32 * 372);
    auto* state = scene.data();
    at<Byte*>(base, 0x8f5008) = state;
    auto* rows = reinterpret_cast<Row*>(state + 65976);
    auto* folders = state + 3648372;
    auto* order = reinterpret_cast<int*>(state + 3648312);
    auto* visible = reinterpret_cast<short*>(state + 3026252);
    auto& cat = at<int>(base, 0x304c77b8);
    auto& folder = at<int>(base, 0x304c77bc);
    auto& cursor = at<int>(base, 0x304c77a0);
    auto& count = at<int>(state, 3026248);
    int categories[] = {3, 6, 7, 14, 9};
    std::memcpy(order, categories, sizeof(categories));
    at<int>(state, 3648308) = 5;
    at<int>(state, 80) = at<int>(state, 84) = 1;
    auto create = [&](int n, int id, bool variant) {
        auto* raw = reinterpret_cast<Byte*>(&rows[n]);
        rows[n].type = rows[n].enabled = 1;
        rows[n].level_variant = variant;
        rows[n].id = id;
        raw[96] = 1;
        raw[105] = id % 3 + 1;
        at<int>(raw, 16) = 350;
        at<int>(raw, 28) = 995;
        Byte* summary = summaries.data() + n * 2216;
        Byte* song = mdb.data() + n * 372;
        at<Byte*>(raw, 120) = summary;
        at<Byte*>(summary, 2168) = song;
        at<int>(song, 0) = id;
    };
    for (int i = 0; i < 4; ++i) create(i, 1001 + i, false);
    int index = 4;
    for (int id : {1, 2, 3, 104, 109, 121, 126, 127, 141, 142, 161, 162}) {
        rows[index].type = 3;
        rows[index].id = id;
        rows[index++].enabled = folders[id] = 1;
    }
    create(16, 1001, true);
    create(17, 1003, true);
    at<int>(state, 3062740) = 1001;
    at<int>(state, 3062740 + 17148) = 1004;
    summaries[620] = summaries[621] = 1;
    summaries[3 * 2216 + 768 + 620] = summaries[3 * 2216 + 768 + 621] = 1;
    auto go = [&](int id, int expect_cat, int expect_folder, int expect_row) {
        assert(count > 0 && count <= 5118);
        View view{{rows, 23127}, {visible, size_t(count)}, {order, 5}, {folders, 234}, cat, folder, cursor};
        auto result = resolve(view, id, exclude);
        assert(result && categories[result->category_index] == expect_cat && result->folder == expect_folder);
        assert(result->row == expect_row);
        cat = result->category_index; folder = result->folder;
        rebuild(result->row);
        assert(cursor >= 0 && cursor < count && visible[cursor] == expect_row && rows[visible[cursor]].id == id);
    };
    for (int guitar : {0, 1}) {
        at<int>(state, 24) = guitar;
        cat = 0; folder = 1; rebuild(-1);
        go(1002, 3, 1, 1); go(1003, 3, 2, 2);
        cat = 1; folder = 104; rebuild(-1);
        go(1003, 6, 109, 17);
        cat = 1; folder = 121; rebuild(-1);
        go(1001, 6, 121, 16);
        for (int category_index : {2, 3}) {
            cat = category_index; folder = 0; rebuild(-1);
            go(1001, categories[cat], cat == 2 ? 126 : 161, 0);
            go(1004, categories[cat], cat == 2 ? 127 : 162, 3);
            go(1002, 9, 0, 1);
            go(1003, 9, 0, 2);
        }
    }
    puts("PASS: 24 real DELTA folder predicates, list rebuilds and cursor checks, GF and DM");
}

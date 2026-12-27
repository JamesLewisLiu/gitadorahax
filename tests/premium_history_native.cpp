#include "premium_history.hpp"
#include "premium_layout.hpp"
#include "3rd_party/MinHook.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string_view>

using Byte = std::uint8_t;

template<class T>
T& at(Byte* bytes, size_t offset) {
    return *reinterpret_cast<T*>(bytes + offset);
}

int wmain(int argc, wchar_t** argv) {
    assert(argc == 2);
    const std::filesystem::path modules = argv[1];
    auto* base = reinterpret_cast<Byte*>(LoadLibraryExW((modules/L"gdxg.dll").c_str(), nullptr,
                                                        DONT_RESOLVE_DLL_REFERENCES));
    assert(base);
    const auto& pe = at<IMAGE_NT_HEADERS64>(base, at<unsigned>(base, 0x3c));
    assert(pe.FileHeader.TimeDateStamp == 0x69435e80 && pe.OptionalHeader.SizeOfImage == 0x35b68000);
    assert(!premium_layout::delta_error(base, true));
    // Change only this test process's mapped image and restore the original page permissions.
    auto flip = [&](unsigned rva) {
        auto* byte = base + rva;
        DWORD old{}, unused{};
        assert(VirtualProtect(byte, 1, PAGE_EXECUTE_READWRITE, &old));
        *byte ^= 1;
        assert(VirtualProtect(byte, 1, old, &unused));
    };
    flip(0x1f1afb); // PF duration
    flip(0x2fd0be); // unrelated song selection UI
    assert(!premium_layout::delta_error(base, true));
    flip(0x1eecd0 + 48); // score store, beyond the original entry signature
    assert(std::string_view(premium_layout::delta_error(base, false)) == "capture: player row store");
    flip(0x1eecd0 + 48);
    flip(0x47c620 + 40); // local gameend writer
    assert(!premium_layout::delta_error(base, false));
    assert(std::string_view(premium_layout::delta_error(base, true)) == "transfer: property writer");
    flip(0x47c620 + 40);
    flip(0x1f1afb);
    flip(0x2fd0be);
    auto* score = base + 0x292d6e0;
    DWORD old{}, unused{};
    assert(VirtualProtect(score, 1, PAGE_READONLY, &old));
    assert(std::string_view(premium_layout::delta_error(base, false)) == "capture: P1 score rows");
    assert(VirtualProtect(score, 1, old, &unused));
    assert(!premium_layout::delta_error(base, true));
    SetDllDirectoryW(modules.c_str());
    auto core = LoadLibraryW((modules/L"avs2-core.dll").c_str());
    assert(core);
    for (auto [offset, ordinal] : {std::pair{0x584e28, 240}, std::pair{0x584f30, 244}}) {
        DWORD old, unused;
        auto& fn = at<FARPROC>(base, offset);
        assert(VirtualProtect(&fn, sizeof(fn), PAGE_READWRITE, &old));
        fn = GetProcAddress(core, MAKEINTRESOURCEA(ordinal));
        assert(fn && VirtualProtect(&fn, sizeof(fn), old, &unused));
    }
    assert(MH_Initialize() == MH_OK && premium_history::install(base));
    assert(MH_EnableHook(MH_ALL_HOOKS) == MH_OK);
    const auto next_scene = reinterpret_cast<std::int64_t(*)()>(base+0x25a0e0);
    base[0x2927b4c] = 3; // Native reset seeds the remaining stages from this byte.
    const auto commit = reinterpret_cast<int*(*)()>(base+0x276890);
    const auto store = reinterpret_cast<std::intptr_t(*)(int,int,const void*)>(base+0x1eecd0);
    const auto advance = reinterpret_cast<std::int64_t(*)(char,char)>(base+0x1ef500);
    const auto reset = reinterpret_cast<std::int64_t(*)()>(base+0x1f20e0);
    auto* context = at<int*>(base, 0x7d73c8);
    std::uint64_t previous = 0;
    for (int mode : {1,2,0}) {
        at<int>(base,0x2927bb0) = mode;
        at<int>(base,0x292a200) = 0;
        at<int>(base,0x2927bb4) = 100000;
        reset();
        assert(premium_history::capture().players[0].empty());
        for (int i = 0; i < 64; ++i) {
            const int index = at<int>(base,0x2927ba8);
            assert(index == std::min(i, 19));
            context[4] = index;
            context[1867] = 0;
            for (int side=0; side<2; ++side) {
                base[0x34bc6055+side] = side == 0 || (i % 3 != 0);
                Byte* row = base+0x34bc6620+283384*side+832*index;
                row[0] = 1;
                at<int>(row,232) = 20000; // Repeat the same chart on purpose.
                at<int>(row,128) = 1000*side+i;
                at<std::uint64_t>(row,304) = 10000+i;
                if (base[0x34bc6055+side])
                    store(side,index,row);
            }
            commit();
            commit();
            auto saved = premium_history::capture();
            if (mode == 0) {
                assert(saved.players[0].empty() && saved.players[1].empty());
                break;
            }
            if (i == 0) {
                assert(saved.generation > previous);
                previous = saved.generation;
            }
            assert(saved.generation == previous);
            assert(saved.players[0].size() == static_cast<unsigned>(i+1));
            for (int side=0; side<2; ++side) {
                size_t entries=0;
                for (int j=0; j<=i; ++j) {
                    if (side && j % 3 == 0)
                        continue;
                    auto& row=saved.players[side].at(entries);
                    assert(saved.stage_numbers[side].at(entries++) == static_cast<unsigned>(j+1));
                    assert(at<int>(row.data(),128)==side*1000+j);
                    assert(at<std::uint64_t>(row.data(),304)==static_cast<unsigned>(10000+j));
                    assert(at<Byte*>(row.data(),552)==row.data()+560);
                }
                assert(saved.players[side].size()==entries);
            }
            // Without this result flag advance only increments the play serial.
            // Let the actual scene selector choose both the next scene and slot.
            base[0x292a215] = 1;
            if (i == 22) {
                advance(1, 0); // skipped result: neither count should move
                assert(at<int>(base,0x292a1f0) == 22 && at<int>(base,0x292a200) == 22);
            }
            advance(0,0);
            assert(at<int>(base,0x292a200) == i + 1);
            assert(at<int>(base,0x2927bb4) == (i == 63 ? 0 : 100000));
            assert(at<int>(base,0x292a1f8) == (i == 63 ? 0 : 3));
            assert(at<int>(base,0x292a1f0) == (i == 63 ? 23 : std::min(i + 1, 22)));
            assert(next_scene() == (i == 63 ? 64 : 56));
        }
    }
    // An expired clock or an already ended credit must still settle on song 23.
    for (bool expired : {false, true}) {
        at<int>(base,0x2927bb0) = 1;
        at<int>(base,0x2927bb4) = 100000;
        reset();
        alignas(8) premium_history::Row row{1};
        for (int n = 1; n <= 23; ++n) {
            store(0, at<int>(base,0x2927ba8), row.data());
            base[0x292a215] = 1;
            if (n == 23) at<int>(base, expired ? 0x2927bb4 : 0x292a1f8) = 0;
            advance(0, 0);
            assert(next_scene() == (n == 23 ? 64 : 56));
        }
        assert(at<int>(base,0x2927bb4) == (expired ? 0 : 100000));
    }
    premium_history::uninstall();
    assert(!premium_history::install(base, 0) && !premium_history::install(base, 65));
    assert(premium_history::install(base, 21) && MH_EnableHook(MH_ALL_HOOKS) == MH_OK);
    at<int>(base,0x2927bb0) = 1;
    reset();
    // Compare a native two-seat song summary with the same data after the
    // twentieth slot has been replaced. The lower skill from a replay must
    // not displace the previous best. Use different GF and Bass charts.
    const auto merge = reinterpret_cast<std::int64_t(*)(Byte*)>(base + 0x264060);
    at<int>(base, 0x3006218c) = 0;
    at<int>(base, 0x30062190) = 23;
    int song = 20020;
    auto summary = [&] {
        alignas(16) std::array<Byte, 2216> entry{};
        at<int*>(entry.data(), 2168) = &song;
        merge(entry.data());
        return entry;
    };
    std::array<Byte, 2216> before{};
    for (int i = 1; i <= 21; ++i) {
        int index = std::min(i - 1, 19);
        for (int seat : {0, 1}) {
            base[0x292a238 + seat * 2322584] = 1;
            alignas(8) std::array<Byte, 832> row{};
            row[0] = row[1] = 1;
            row[157] = row[156] = i == 20;
            row[158] = seat;
            row[168] = i == 20 ? 6 : 2;
            at<int>(row.data(), 220) = 4;
            at<int>(row.data(), 232) = i >= 20 ? song : 20000 + i;
            at<int>(row.data(), 172) = i == 20 ? 18000 + seat : 100;
            at<int>(row.data(), 176) = i == 20 ? 9900 + seat : 100;
            at<int>(row.data(), 740) = 2;
            store(seat, index, row.data());
        }
        if (i == 20) before = summary();
        at<int>(base,0x2927bb4) = 123456;
        advance(0, 0);
        assert(at<int>(base,0x2927bb4) == (i == 21 ? 0 : 123456));
    }
    assert(premium_history::capture().players[0].size() == 21);
    auto after = summary();
    for (int seat : {0, 1}) {
        Byte* best = after.data() + 768 * seat;
        assert(best[621] == 4 + 4 * seat);
        assert(at<short>(best, 622) == 18000 + seat);
        assert(at<int>(best, 636 + (4 + seat * 5) * 4) == 9900 + seat);
        assert(std::memcmp(best + 616, before.data() + 768 * seat + 616, 60) == 0);
        assert(best[960 + 5 * seat + 3] == 7); // Native rank + 1, not the lower replay rank.
        assert(std::memcmp(best + 960, before.data() + 768 * seat + 960, 10) == 0);
    }
    reset();
    auto fresh = summary();
    assert(fresh[963] != 7);
    assert(at<short>(fresh.data(), 622) != 18000);
    // Change songs at 21. Compare displaced clears and ranks to the unmodified
    // native bank, including the two instrument-specific exclusion flags.
    for (int instrument : {0, 1}) {
        at<int>(base, 0x3006218c) = instrument;
        for (int test = 0; test < 16; ++test) {
            const int difficulty = 1 + test % 4;
            const int flags = test / 4;
            reset();
            at<int>(base,0x2927bb4) = 100000;
            for (int n = 1; n <= 21; ++n) {
                for (int seat : {0, 1}) {
                    alignas(8) premium_history::Row row{1, 1};
                    row[158] = seat;
                    row[168] = 6 - seat;
                    at<int>(row.data(), 220) = difficulty;
                    at<int>(row.data(), 232) = 20000 + n;
                    at<int>(row.data(), 608) = flags & 1;
                    at<int>(row.data(), 612) = flags & 2;
                    at<int>(row.data(), 740) = 2;
                    store(seat, at<int>(base,0x2927ba8), row.data());
                }
                if (n == 20) before = summary();
                base[0x292a215] = 1;
                advance(0, 0);
                assert(next_scene() == (n == 21 ? 64 : 56));
            }
            after = summary();
            for (int seat : {0, 1}) {
                auto* expected = before.data() + seat * 768;
                auto* actual = after.data() + seat * 768;
                assert(std::memcmp(expected + 616, actual + 616, 4) == 0);
                assert(std::memcmp(expected + 960, actual + 960, 10) == 0);
            }
        }
    }
    premium_history::uninstall();
    assert(MH_Uninitialize()==MH_OK);
    puts("PASS: both timed modes, normal mode, both native copy sites, per-player stage ordinals, repeated charts and callbacks, 64 native scene transitions, early ends, GF/Bass/DM ranks, next credit");
}

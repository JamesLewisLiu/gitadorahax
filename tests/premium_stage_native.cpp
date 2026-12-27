#include "premium_stage.hpp"
#include <windows.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

using Byte = std::uint8_t;
template<class T> T& at(Byte* p, std::size_t n) {
    return *reinterpret_cast<T*>(p + n);
}

int wmain(int argc, wchar_t** argv) {
    assert(argc == 2);
    const auto dll = std::filesystem::path(argv[1]) / L"gdxg.dll";
    auto* base = reinterpret_cast<Byte*>(LoadLibraryExW(dll.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES));
    assert(base);
    const auto& pe = at<IMAGE_NT_HEADERS64>(base, at<unsigned>(base, 0x3c));
    assert(pe.FileHeader.TimeDateStamp == 0x69435e80 && pe.OptionalHeader.SizeOfImage == 0x35b68000);
    const auto pack = reinterpret_cast<void*(*)(void*, int)>(base + 0x34e000);
    at<int>(base, 0x2927bb0) = 1;
    for (int player : {0, 1}) {
        auto* profile = base + 0x292a238 + 2322584 * player;
        profile[0] = profile[4] = 1;
        at<unsigned>(profile, 0x230764) = 1;
        for (unsigned i = 0; i < 40; ++i) {
            auto* source = profile + 13480;
            std::memset(source, 0, sizeof(premium_history::Row));
            source[0] = 1;
            source[1] = (i & 1) != 0;
            source[7] = (i & 2) != 0;
            source[156] = (i & 4) != 0;
            source[157] = (i & 8) != 0;
            source[158] = i / 20;
            at<Byte*>(source, 552) = source + 560;
            at<std::uint32_t>(source, 740) = (i / 5) % 4;
            at<std::uint32_t>(source, 220) = i % 5;
            for (auto offset : {232,176,324,128,28,8,12,16,20,24,36,40,44,60,64,68})
                at<std::uint32_t>(source, offset) = 2 * offset + 7 * i + player;
            at<std::uint64_t>(source, 304) = 1780000000000ULL + i;
            at<std::uint64_t>(source, 264) = 0xf01234567890abcdULL - i;
            at<std::uint16_t>(source, 272) = 313 + i;
            at<std::int8_t>(source, 168) = static_cast<std::int8_t>(i) - 2;
            at<int>(source, 332) = i % 3;
            alignas(8) std::array<Byte, 95216> out{};
            pack(out.data(), player);
            auto* wire = out.data() + 47576 * player + 19576;
            premium_history::Row row;
            std::memcpy(row.data(), source, row.size());
            std::fill_n(row.begin() + 552, sizeof(void*), 0xff); // Never follow captured pointers.
            const auto result = premium_stage::decode(row);
            assert(result && result->has_timing);
            assert(result->date_ms == at<std::uint64_t>(wire, 0));
            assert(result->musicid == at<int>(wire, 12));
            assert(result->seq == at<std::uint16_t>(wire, 16));
            assert(result->new_skill == at<int>(wire, 24));
            assert(result->clear == bool(wire[28]));
            assert(result->fullcombo == bool(wire[30]));
            assert(result->excellent == bool(wire[31]));
            assert(result->perc == at<int>(wire, 36));
            assert(result->rank == at<std::int8_t>(wire, 44));
            assert(result->score == at<int>(wire, 48));
            assert(result->combo == at<int>(wire, 52));
            assert(result->perfect == at<int>(wire, 68));
            assert(result->great == at<int>(wire, 72));
            assert(result->good == at<int>(wire, 76));
            assert(result->ok == at<int>(wire, 80));
            assert(result->miss == at<int>(wire, 84));
            assert(result->fast == at<int>(wire, 88));
            assert(result->slow == at<int>(wire, 92));
            assert(result->meter == at<std::uint64_t>(wire, 120));
            assert(result->meter_prog == at<std::int16_t>(wire, 128));
            assert(result->is_new_meter == bool(wire[146]));
            at<unsigned>(row.data(), 220) = 5;
            assert(!premium_stage::decode(row));
            row[0] = 0;
            at<unsigned>(row.data(), 220) = 1;
            assert(!premium_stage::decode(row));
        }
    }
    puts("PASS: 80 M32-007 native gameend packs matched all transferred score fields; invalid rows rejected");
}

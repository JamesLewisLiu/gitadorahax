#include "premium_layout.hpp"
#include "3rd_party/md5.h"

#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <span>

namespace premium_layout {
namespace {
using Byte = std::uint8_t;
struct Range {
    unsigned rva, size;
    const char* name;
    const char* digest; // Code bytes only. Live score and queue values are mutable.
};
constexpr unsigned row_bytes = 23 * 832;
constexpr Range capture[] = {
    {0x276890, 0xD6, "capture: stage copy", "eeb8b4be7f46901f23b9b354391d116c"},
    {0x1eecd0, 0x91, "capture: player row store", "0f3842cfa9511f629a3fe6a22fa4d215"},
    {0x2b7e30, 0x21A1, "capture: play preparation", "4c84e397af13cd9442963d26cbfb0504"},
    {0x2ecf10, 0x1314, "capture: chart preparation", "04ac64182eef0a6938d19edcdcae92da"},
    {0x1ef500, 0x17E, "capture: advance", "d7627e1298bd41dabec04871d86bcbfd"},
    {0x1f20e0, 0x64, "capture: session reset", "ba74c8c9fbce30641c9b02b5cab7b51c"},
    {0x1f1fd0, 0x8D, "capture: stage slot selection", "c8dedc394ebf69cd8cce58ef40292dd4"},
    {0x7d73c8, 8, "capture: chart context pointer", nullptr},
    {0x2927ba8, 16, "capture: current slot, PF mode and clock", nullptr},
    {0x292a1f0, 0x28, "capture: session stage counters", nullptr},
    {0x292d6e0, row_bytes, "capture: P1 score rows", nullptr},
    {0x292d6e0 + 2322584, row_bytes, "capture: P2 score rows", nullptr},
    {0x34bc6055, 2, "capture: active seats", nullptr},
    {0x34bc6620, row_bytes, "capture: P1 source rows", nullptr},
    {0x34bc6620 + 283384, row_bytes, "capture: P2 source rows", nullptr},
};
constexpr Range transfer[] = {
    {0x264060, 0x77E, "selection: merge per-song SKILL", "b022fe6176af7d6c2f2f325b67b11e17"},
    {0x3006218c, 8, "selection: instrument and stage count", nullptr},
    {0x292a238, 1, "selection: P1 profile", nullptr},
    {0x292a238 + 2322584, 1, "selection: P2 profile", nullptr},
    {0x34d9b0, 0x3B3, "transfer: gameend builder", "e6bf43b9c6d2e16f833bfea3ab3c2e81"},
    {0x34e000, 0x7B6, "transfer: player score packer", "47e1b4b9e9b43aeb3ddff1cbc7305315"},
    {0x47c1b0, 0xAF, "transfer: job acceptor", "0d8a158db0c109b12bfd86e0143d184f"},
    {0x47c620, 0x4082, "transfer: property writer", "50b8c8aff0a29b8852a3bea566fbb02f"},
    {0x47bf60, 0x3B, "transfer: staged buffer release", "040dfd5d59af771dc92f01171299398d"},
    {0x15ee8bb8, 4, "transfer: instrument", nullptr},
    {0x2ffc9350, 8 * 88, "transfer: gameend queue", nullptr},
    {0x300966e0, 192 + 30 * 184, "transfer: stage analysis", nullptr},
    {0x30478890, 95216, "transfer: gameend payload", nullptr},
};

bool mapped(const Byte* image, unsigned rva, unsigned size, std::initializer_list<DWORD> protections) {
    const Byte* cursor = image + rva;
    const Byte* end = cursor + size;
    while (cursor < end) {
        MEMORY_BASIC_INFORMATION page{};
        if (!VirtualQuery(cursor, &page, sizeof(page)) || page.AllocationBase != image ||
            page.State != MEM_COMMIT || page.Type != MEM_IMAGE || (page.Protect & PAGE_GUARD) ||
            std::find(protections.begin(), protections.end(), page.Protect & 0xff) == protections.end())
            return false;
        cursor = static_cast<const Byte*>(page.BaseAddress) + page.RegionSize;
    }
    return true;
}

const char* check(const Byte* image, std::span<const IMAGE_SECTION_HEADER> sections,
                  std::span<const Range> ranges) {
    for (const auto& r : ranges) {
        const bool code = r.digest != nullptr;
        const bool section_ok = std::any_of(sections.begin(), sections.end(), [&](const auto& s) {
            const auto mask = IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE | IMAGE_SCN_MEM_EXECUTE;
            const unsigned expected = IMAGE_SCN_MEM_READ | (code ? IMAGE_SCN_MEM_EXECUTE : IMAGE_SCN_MEM_WRITE);
            return (s.Characteristics & mask) == expected && r.rva >= s.VirtualAddress &&
                   std::uint64_t(r.rva) + r.size <= std::uint64_t(s.VirtualAddress) + s.Misc.VirtualSize;
        });
        if (!section_ok)
            return r.name;
        if (code) {
            if (!mapped(image, r.rva, r.size, {PAGE_EXECUTE_READ, PAGE_EXECUTE_READWRITE, PAGE_EXECUTE_WRITECOPY}) ||
                MD5()(image + r.rva, r.size) != r.digest)
                return r.name;
        } else if (!mapped(image, r.rva, r.size, {PAGE_READWRITE, PAGE_WRITECOPY})) {
            return r.name;
        }
    }
    return nullptr;
}
}

const char* delta_error(const Byte* image, bool with_transfer) {
    constexpr const char* identity = "M32-007 PE identity or section table";
    if (!image || !mapped(image, 0, sizeof(IMAGE_DOS_HEADER), {PAGE_READONLY, PAGE_READWRITE, PAGE_WRITECOPY}))
        return identity;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 65536 ||
        !mapped(image, static_cast<unsigned>(dos->e_lfanew), sizeof(IMAGE_NT_HEADERS64),
                {PAGE_READONLY, PAGE_READWRITE, PAGE_WRITECOPY}))
        return identity;
    const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image + dos->e_lfanew);
    if (pe->Signature != IMAGE_NT_SIGNATURE || pe->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        pe->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        pe->FileHeader.TimeDateStamp != 0x69435e80 || pe->OptionalHeader.SizeOfImage != 0x35b68000 ||
        pe->FileHeader.SizeOfOptionalHeader != sizeof(IMAGE_OPTIONAL_HEADER64) ||
        !pe->FileHeader.NumberOfSections || pe->FileHeader.NumberOfSections > 96)
        return identity;
    const auto* first = IMAGE_FIRST_SECTION(pe);
    const unsigned offset = static_cast<unsigned>(reinterpret_cast<const Byte*>(first) - image);
    const unsigned length = pe->FileHeader.NumberOfSections * sizeof(IMAGE_SECTION_HEADER);
    if (offset + length > pe->OptionalHeader.SizeOfHeaders ||
        !mapped(image, offset, length, {PAGE_READONLY, PAGE_READWRITE, PAGE_WRITECOPY}))
        return identity;
    const std::span sections(first, pe->FileHeader.NumberOfSections);
    if (const char* error = check(image, sections, capture))
        return error;
    return with_transfer ? check(image, sections, transfer) : nullptr;
}
}

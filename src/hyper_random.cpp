#include "hyper_random.hpp"
#include "3rd_party/MinHook.h"
#include "3rd_party/md5.h"
#include "log.hpp"

#include <algorithm>
#include <array>
#include <iterator>
#include <cstring>
#include <span>
#include <stdexcept>

namespace hyper_random {
namespace {
using Byte = std::uint8_t;
Byte* game;
constexpr int hyper_item = 54;
constexpr unsigned first_mode = 5;
constexpr const char* labels[] = {
    "[sz:22]H.RANDOM", "[sz:22]H.S.RANDOM", "[sz:22]H.RANDOM+", "[sz:22]H.S.RANDOM+",
};

// DELTA has room for one more GF row but only seven buttons per row. Both
// rows edit the original RANDOM field (playstyle[5]); no second saved value.
std::int64_t (*set_option)(int, unsigned);
std::int64_t (*get_option)(int, unsigned);
std::int64_t (*icon_base)(int);
const char* (*help_text)(int, int, int, Byte, int);
char (*refresh)(unsigned);

unsigned& mode() { return *reinterpret_cast<unsigned*>(game + 0x2f4d114); }

std::int64_t set_button(int item, unsigned button) {
    if (item != hyper_item) return set_option(item, button);
    if (button < std::size(labels)) mode() = first_mode + button;
    return mode();
}

std::int64_t highlighted(int item, unsigned button) {
    if (item != hyper_item) return get_option(item, button);
    return mode() - first_mode; // The unsigned underflow is outside the four visible buttons.
}

// The optimized game callers retain the row and column in R9/R10 across
// this leaf function, even though the usual Windows ABI treats them as volatile.
#if defined(__clang__)
__attribute__((preserve_most))
#else
__attribute__((target("general-regs-only"), no_caller_saved_registers))
#endif
std::int64_t caption(int item) {
    return item == hyper_item ? 705 : icon_base(item);
}

const char* help(int language, int item, int button, Byte option, int line) {
    if (item != hyper_item) return help_text(language, item, button, option, line);
    return !line && unsigned(button) < std::size(labels) ? labels[button] : "";
}

void init_buttons() {
    // Reapply after the game has run its global descriptor constructors.
    constexpr std::uint64_t button = 0x100000002ULL;
    auto* table = reinterpret_cast<std::uint64_t*>(game + 0x2f4aea0);
    std::fill_n(table, std::size(labels), button);
}

char refresh_buttons(unsigned page) {
    init_buttons();
    return refresh(page);
}

// WAVE supports four HYPER variants. FUZZ-UP has just one native
// seqCreateHyperRandomSequence branch (mode 3) and smaller player records.
struct Menu {
    unsigned menu, preview, limit, stride, cursor, order, items, values, rows;
};
constexpr Menu fuzz_menu{0x614ae8,0xb78e0,0,17072,3348,3576,3796,3356,54};
constexpr Menu wave_feb{0x430918,0xb0fc0,0xab790,19768,3328,3564,3792,3336,56};
constexpr Menu wave_apr{0x433988,0xb0e90,0xab660,19768,3328,3564,3792,3336,56};
const Menu* layout;
std::int64_t (*preview)(int);
std::int64_t (*rebuild)(int, int);

// The FUZZ-UP constructor uses a shared constant for many settings. Set
// only the GF RANDOM row's maximum when it rebuilds the visible row list.
std::int64_t fuzz_rows(int seat, int reason) {
    auto menu = *reinterpret_cast<int**>(game + 0x60b268);
    if (menu && *menu == 1 && unsigned(seat) < 2) {
        auto* player = menu + seat * (fuzz_menu.stride / sizeof(int));
        const unsigned count = player[3973];
        if (count <= fuzz_menu.rows) {
            for (unsigned i = 0; i < count; ++i) {
                if (player[949 + i] == 9 && player[1003 + i] == 2)
                    player[1003 + i] = 3;
            }
        }
    }
    return rebuild(seat, reason);
}

int* selected_random(int seat) {
    const auto menu = *reinterpret_cast<int**>(game + layout->menu);
    if (!menu || *menu != 1 || unsigned(seat) >= 2) return nullptr;
    auto* player = menu + seat * (layout->stride / sizeof(int));
    const unsigned cursor = player[layout->cursor / 4];
    if (cursor >= layout->rows) return nullptr;
    const unsigned row = player[layout->order / 4 + cursor];
    if (row >= layout->rows || player[layout->items / 4 + row] != 9) return nullptr;
    return &player[layout->values / 4 + row];
}

// Only the side preview borrows a stock image; the real value is retained
// for the menu caption, gameplay and native playstyle[10] save path.
std::int64_t legacy_preview(int seat) {
    auto* value = selected_random(seat);
    const bool fuzz = layout == &fuzz_menu;
    if (!value || (fuzz ? *value != 3 : (*value < 5 || *value > 8))) return preview(seat);
    struct Restore {
        int& field;
        int original;
        ~Restore() { field = original; }
    } restore{*value, *value};
    *value -= fuzz ? 2 : 4;
    return preview(seat);
}

struct Range { unsigned rva, size; const char* stock; const char* external; };
// Hash the affected option routines and tables in memory, not unrelated
// gameplay code. The last column recognizes the previous Spice button patch.
constexpr Range delta[] = {
    {0x2ef980,0x2cc,"da21ece80e2703747c07e295f0a55bce","9ed15c69237e70a7c095fa04e8fc46b5"},
    {0x2effe0,0x2e0,"b05a2233be6054693ebdadfc53c6299f","07f2e6922a121662313fe250ad4ae1d0"},
    {0x2f02d0,0x462,"9676db65a6174ebe6014595d336cb786","625eb4940276feabb595582c1c8d0807"},
    {0x2f0aa0,0x295,"ca1c3c27ab6877bae607fd191499271d","321f81a4b17f559d5ba0b73b1a135e46"},
    {0x2f13a0,0xf46,"b2222a97eedbe85d47aafb004e3464f5",nullptr},
    {0x2f55c0,0x10e1,"3bbc9baa600e57834f60dfecb26c2af3","cf72d628d434f28039e2685aaa2cad22"},
    {0x3d38e0,0x1ba,"2170eaa7e08a720aea205ff8dc815c93","bdc5b87a9632a83b768fd5f1a0856e6c"},
    {0x7d9c80,0x20,"36f634f1010c5dfbf9a8b4921f37687f","3c2dc79d79baae4bcf9cddec916b0aa5"},
};
constexpr Range fuzz_ranges[] = {
    {0xb1e80,0x1d8c,"2de506f22dce2b5dec2335cf82a47d4e",nullptr},
    {0xb49e0,0x2cb,"21233b9f8aaa4af22a0f86aaec6a6443",nullptr},
    {0xb78e0,0x58c,"e70983211913bb2956b3f6bd79050a58",nullptr},
};
constexpr Range wave_feb_ranges[] = {
    {0xab170,0x1ed4,"7620b9aca5d7f0b79cf34a54bf51df51",nullptr},
    {0xb0fc0,0x5a8,"7e2b1d17eb48199ebc648184dd5b7f7a",nullptr},
};
constexpr Range wave[] = {
    {0xab040,0x1ed4,"91b8d7fadd6c8db84e74d776e72f2340","4fea2bf5a1f1057b6a93e9ff25de365c"},
    {0xb0e90,0x5a8,"15757325a30f3de7e76772d29a959502","b1cada607e16e4f19d536f9878d6f82f"},
};

bool mapped(const Byte* image, unsigned rva, size_t size, bool writable = false) {
    MEMORY_BASIC_INFORMATION page{};
    const auto* address = image + rva;
    if (!VirtualQuery(address, &page, sizeof(page)) || page.AllocationBase != image ||
        page.State != MEM_COMMIT || page.Type != MEM_IMAGE || (page.Protect & PAGE_GUARD) ||
        address + size > static_cast<const Byte*>(page.BaseAddress) + page.RegionSize) return false;
    const auto flags = page.Protect & 0xff;
    return flags == PAGE_READWRITE || flags == PAGE_WRITECOPY || (!writable &&
           (flags == PAGE_EXECUTE_READ || flags == PAGE_EXECUTE_READWRITE || flags == PAGE_EXECUTE_WRITECOPY));
}

struct Hook { unsigned rva; void* replacement; void** original; };
struct Edit { unsigned rva; const void* value; size_t size; };

template<size_t N, size_t M = 0>
void apply(const Hook (&hooks)[N], const std::array<Edit, M>& edits = {}) {
    // Acquire every page before changing any table. Some edits share a page,
    // so release in reverse order. The main hook initializer enables MinHook.
    std::array<DWORD, M> protection{};
    size_t pages = 0, created = 0;
    for (const auto& edit : edits) {
        if (!VirtualProtect(game + edit.rva, edit.size, PAGE_EXECUTE_READWRITE, &protection[pages])) break;
        ++pages;
    }
    if (pages == M) {
        for (const auto& hook : hooks) {
            if (MH_CreateHook(game + hook.rva, hook.replacement, hook.original) != MH_OK) break;
            ++created;
        }
    }
    if (created == N) {
        for (const auto& edit : edits) {
            std::memcpy(game + edit.rva, edit.value, edit.size);
            FlushInstructionCache(GetCurrentProcess(), game + edit.rva, edit.size);
        }
    } else {
        while (created) MH_RemoveHook(game + hooks[--created].rva);
    }
    while (pages) {
        const auto& edit = edits[--pages];
        DWORD ignored{};
        if (!VirtualProtect(game + edit.rva, edit.size, protection[pages], &ignored))
            log_warning("HYPER RANDOM: could not restore page protection at {:#x}", edit.rva);
    }
    if (created != N) {
        game = nullptr;
        throw std::runtime_error("could not register option hooks");
    }
}
}

void install(Byte* image, bool legacy, void (*prepare_options)(bool fuzz)) {
    if (!image || game) return;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 4096) return;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64) return;
    const auto stamp = nt->FileHeader.TimeDateStamp;
    const auto size = nt->OptionalHeader.SizeOfImage;
    std::span<const Range> ranges;
    if (!legacy && stamp == 0x69435e80 && size == 0x35b68000) {
        ranges = delta;
    } else if (legacy && stamp == 0x65c44dda && size == 0x2719000) {
        layout = &fuzz_menu;
        ranges = fuzz_ranges;
    } else if (legacy && stamp == 0x67a4777e && size == 0x2692000) {
        layout = &wave_feb;
        ranges = wave_feb_ranges;
    } else if (legacy && stamp == 0x67fc856a && size == 0x2695000) {
        layout = &wave_apr;
        ranges = wave;
    } else {
        return;
    }
    bool stock = true, external = true;
    for (const auto& r : ranges) {
        if (!mapped(image, r.rva, r.size)) throw std::runtime_error("unavailable menu range");
        const auto digest = MD5()(image + r.rva, r.size);
        stock &= digest == r.stock;
        external &= digest == (r.external ? r.external : r.stock);
    }
    if (!stock && !external) throw std::runtime_error("unknown or partially patched menu; not combining patches");
    if (legacy && !mapped(image, layout->menu, sizeof(void*), true))
        throw std::runtime_error("unexpected preview layout");
    if (!legacy) {
        if (!mapped(image, 0x2f4aea0, 56, true) || !mapped(image, 0x2f4d114, 4, true) ||
            !mapped(image, 0x7d9c80, 32, true)) throw std::runtime_error("unexpected option layout");
        const auto* descriptors = reinterpret_cast<const std::uint64_t*>(image + 0x2f4aea0);
        if (stock && !std::all_of(descriptors, descriptors + 7, [](auto value) { return value == 0; }))
            throw std::runtime_error("GF option row already in use");
        prepare_options(false);
    } else if (layout == &fuzz_menu) {
        if (!mapped(image, 0x60b268, sizeof(void*), true)) throw std::runtime_error("unexpected FUZZ-UP menu");
        prepare_options(true);
    }
    if (!stock && external) {
        log_info("HYPER RANDOM: existing Spice menu detected; no duplicate hooks");
        return;
    }
    game = image;
    if (legacy && layout == &fuzz_menu) {
        const Hook hooks[] = {
            {0xb49e0, (void*)fuzz_rows, (void**)&rebuild},
            {layout->preview, (void*)legacy_preview, (void**)&preview},
        };
        apply(hooks);
        log_info("HYPER RANDOM: FUZZ-UP 2024022000 GF four-mode menu registered");
        return;
    } else if (legacy) {
        constexpr Byte limit = 8;
        const Hook hooks[] = {{layout->preview, (void*)legacy_preview, (void**)&preview}};
        const std::array<Edit, 1> edits{{{layout->limit, &limit, sizeof(limit)}}};
        apply(hooks, edits);
    } else {
        const Hook hooks[] = {
            {0x2ef980, (void*)caption, (void**)&icon_base},
            {0x2f02d0, (void*)set_button, (void**)&set_option},
            {0x2f05a0, (void*)highlighted, (void**)&get_option},
            {0x3d38e0, (void*)help, (void**)&help_text},
            {0x2f13a0, (void*)refresh_buttons, (void**)&refresh},
        };
        // Copy RANDOM's native dispatch entries; keep the DM page untouched.
        constexpr int rows[] = {hyper_item, 4, 5, 6, 8};
        const std::array<Edit, 3> edits{{
            {0x2f0290, image + 0x2f01bc + 4, 4}, // playstyle slot
            {0x2f0d29, image + 0x2f0cf4 + 1, 1}, // button icon
            {0x2f6695, image + 0x2f6660 + 1, 1}, // row caption
        }};
        apply(hooks, edits);
        // The page list and descriptors are writable data, not executable code.
        init_buttons();
        std::memcpy(game + 0x7d9c8c, rows, sizeof(rows));
    }
    log_info("HYPER RANDOM: {} GF nine-mode menu registered", legacy ? "M32-006" : "M32-007");
}
} // namespace hyper_random

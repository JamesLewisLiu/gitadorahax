#include "select_timer.hpp"

#include <windows.h>

#include <cstring>

#include "3rd_party/MinHook.h"

#include "log.hpp"

namespace select_timer {
namespace {
using Tick = void (*)();

Tick native_tick;
SongSelectClock selection;

__declspec(noinline) void tick() {
    // The song-select update restores its stack and tail-calls the common clock.
    // The original caller therefore distinguishes it from timers in other scenes.
    if (selection.paused(__builtin_return_address(0)))
        return;
    native_tick();
}

const volatile int32_t* data_field(
    const uint8_t* image, const IMAGE_NT_HEADERS64& nt, int64_t rva) {
    if (rva < 0 || (rva % alignof(int32_t)) != 0 || rva + 4 > nt.OptionalHeader.SizeOfImage)
        return nullptr;
    const auto* sections = IMAGE_FIRST_SECTION(&nt);
    for (unsigned i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
        const auto& s = sections[i];
        if ((s.Characteristics & IMAGE_SCN_MEM_WRITE) &&
            !(s.Characteristics & IMAGE_SCN_MEM_EXECUTE) && rva >= s.VirtualAddress &&
            rva + 4 <= int64_t(s.VirtualAddress) + s.Misc.VirtualSize)
            return reinterpret_cast<const volatile int32_t*>(image + rva);
    }
    return nullptr;
}

bool install_for(HMODULE module, bool monolithic) {
    const auto* base = reinterpret_cast<const uint8_t*>(module);
    const auto* nt   = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
        base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64)
        return false;
    const auto* sections = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const auto& s = sections[i];
        if (std::memcmp(s.Name, ".text\0\0\0", 8) || !(s.Characteristics & IMAGE_SCN_MEM_EXECUTE) ||
            uint64_t(s.VirtualAddress) + s.Misc.VirtualSize > nt->OptionalHeader.SizeOfImage)
            continue;
        const std::span text(base + s.VirtualAddress, s.Misc.VirtualSize);
        auto found = resolve(text);
        if (!found || found->caller_return >= text.size() || found->tick >= text.size())
            return false;
        const auto* pane = data_field(base, *nt, s.VirtualAddress + found->pane);
        const auto* mode =
            found->mode == -1 ? nullptr : data_field(base, *nt, s.VirtualAddress + found->mode);
        if (!pane || (found->mode != -1 && !mode))
            return false;
        auto* clock = const_cast<uint8_t*>(text.data() + found->tick);
        if (MH_CreateHook(clock, reinterpret_cast<void*>(&tick),
                reinterpret_cast<void**>(&native_tick)) != MH_OK)
            return false;
        selection = {text.data() + found->caller_return, pane, mode};
        // init_internal enables the registered hooks together after initialization.
        log_info("GITADORA normal song-select timer registered ({} + {:#x})",
            monolithic ? "gdxg.dll" : "game.dll", s.VirtualAddress + found->caller_return);
        return true;
    }
    return false;
}
} // namespace

void install() {
    const auto game  = GetModuleHandleW(L"game.dll");
    const auto delta = GetModuleHandleW(L"gdxg.dll");
    if ((game && install_for(game, false)) || (delta && install_for(delta, true)))
        return;
    log_info("GITADORA normal song-select timer: no compatible clock found");
}
} // namespace select_timer

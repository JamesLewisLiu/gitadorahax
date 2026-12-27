#include <windows.h>

#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

#include "select_timer.hpp"

// Without a fixture, exercise the mode/pane routing used by the live clock.
// Pass a local game.dll or gdxg.dll to additionally check its native call sites.
int wmain(int argc, wchar_t** argv) {
    const int select_call = 0, other_call = 1;
    int32_t pane = 0;
    int32_t mode = 0;
    for (const auto* pf : {static_cast<int32_t*>(nullptr), &mode}) {
        select_timer::SongSelectClock clock{&select_call, &pane, pf};
        for (pane = 0; pane <= 4; ++pane) {
            for (mode = 0; mode <= 2; ++mode) {
                assert(clock.paused(&select_call) == (pane == 0 && (!pf || mode == 0)));
                assert(!clock.paused(&other_call));
            }
        }
    }
    assert(!select_timer::resolve({}));
    if (argc == 1)
        return 0;
    const auto image =
        reinterpret_cast<uint8_t*>(LoadLibraryExW(argv[1], nullptr, DONT_RESOLVE_DLL_REFERENCES));
    assert(image);
    const auto nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(
        image + reinterpret_cast<IMAGE_DOS_HEADER*>(image)->e_lfanew);
    const auto sections = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const auto& s = sections[i];
        if (std::memcmp(s.Name, ".text\0\0\0", 8))
            continue;
        const std::span text(image + s.VirtualAddress, s.Misc.VirtualSize);
        const auto found = select_timer::resolve(text);
        assert(found);
        const auto rva = s.VirtualAddress;
        int32_t relative;
        std::memcpy(&relative, text.data() + found->caller_return - 4, 4);
        assert(text[found->caller_return - 5] == 0xe8);
        assert(int64_t(found->caller_return) + relative == int64_t(found->update));
        std::printf("update=%zx tick=%zx caller=%zx pane=%llx mode=%llx\n", rva + found->update,
            rva + found->tick, rva + found->caller_return,
            static_cast<unsigned long long>(rva + found->pane),
            static_cast<unsigned long long>(found->mode == -1 ? 0 : rva + found->mode));
        assert(!select_timer::resolve(text.first(found->caller_return - 4)));
        std::vector<uint8_t> changed(text.begin(), text.end());
        changed[found->tick] = 0;
        assert(!select_timer::resolve(changed));
        changed.assign(text.begin(), text.end());
        changed.insert(changed.end(), text.begin(), text.end());
        assert(!select_timer::resolve(changed));
        return 0;
    }
    return 1;
}

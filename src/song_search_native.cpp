#include "song_search_layer.hpp"
#include "song_search_text.hpp"
#include "3rd_party/MinHook.h"
#include "3rd_party/md5.h"
#include "log.hpp"

#include <algorithm>
#include <windows.h>

namespace song_search {
namespace {
using Byte = std::uint8_t;
Byte* game;
std::shared_ptr<const Catalog> catalog;
void (*dispatch)(Byte*);
std::int64_t (*controls)();
std::int64_t (*present)();
std::int64_t (*release_view)(Byte*);

// Keep the selection and touch objects on the game thread. The presentation
// hook receives an immutable bitmap, never a pointer to a native song row.
struct Session {
    Byte* scene;
    Byte* panel;
    std::shared_ptr<Request> request;
};
Session active{};

template<typename T> T& at(Byte* p, size_t offset) { return *reinterpret_cast<T*>(p + offset); }
Byte* scene() { return at<Byte*>(game, 0x8f5008); }
int& category() { return at<int>(game, 0x304c77b8); }
int& folder() { return at<int>(game, 0x304c77bc); }
int& cursor() { return at<int>(game, 0x304c77a0); }
constexpr int max_rows = 23127, max_visible = 5118;
constexpr size_t panel_ptr = 4111416, button = 4808 + 2272;

std::optional<View> view(Byte* state) {
    const int cats = at<int>(state, 3648308);
    const int count = at<int>(state, 3026248);
    if (cats <= 0 || cats > 15 || count <= 0 || count > max_visible) return {};
    auto wrap = [](int n, int size) { return (n % size + size) % size; };
    return View{{reinterpret_cast<Row*>(state + 65976), max_rows},
                {reinterpret_cast<std::int16_t*>(state + 3026252), size_t(count)},
                {reinterpret_cast<int*>(state + 3648312), size_t(cats)},
                {state + 3648372, 234}, wrap(category(), cats), folder(), wrap(cursor(), count)};
}

bool browsing(Byte* state, Byte* panel) {
    return state && panel && panel == at<Byte*>(state, panel_ptr) && at<int>(state, 120) == 2 &&
           state[45428] && !state[4111392] && !at<int>(game, 0x304c77c4) &&
           at<int>(panel, 22280) == 1 && at<void*>(panel, 22160) &&
           (!at<int>(game, 0x2927bb0) || at<int>(game, 0x2927bb4) > 0);
}

void cancel() {
    if (!active.request) return;
    active.request->choice.store(Request::cancelled);
    hide();
    active = {};
}

// The stock category/folder handlers rebuild the visible index, normalize
// sorting and pick the exact source row. Unlike the canned SKILL shortcut,
// this also handles folder 0 (ALL MUSIC) and duplicate LEVEL rows.
bool move_to(Byte* state, const Target& target) {
    category() = target.category_index;
    folder() = target.folder;
    reinterpret_cast<std::int64_t (*)(int)>(game + 0x3db5e0)(target.row);
    const auto updated = view(state);
    return updated && updated->visible[updated->cursor] == target.row;
}

bool locate(Byte* state, int id) {
    const auto list = view(state);
    if (!list) return false;
    const auto excluded = reinterpret_cast<Excluded>(game + 0x330e70);
    const auto target = resolve(*list, id, excluded);
    if (!target) return false;
    // Save indices, not references into the list the game is about to rebuild.
    const Target previous{list->category_index, list->folder, list->visible[list->cursor]};
    const int previous_sort = at<int>(state, 4019104);
    auto destination = *target;
    bool found = move_to(state, destination);
    if (!found && list->categories[destination.category_index] != 9) {
        const auto rebuilt = view(state);
        if (rebuilt) {
            if (auto all = resolve(*rebuilt, id, excluded, true)) {
                destination = *all;
                found = move_to(state, destination);
            }
        }
    }
    if (!found) {
        at<int>(state, 4019104) = previous_sort;
        move_to(state, previous);
    }
    // Follow the native category jump's refresh path. No decide/play action.
    reinterpret_cast<std::int64_t (*)()>(game + 0x303280)();
    reinterpret_cast<std::int64_t (*)(char)>(game + 0x303410)(1);
    reinterpret_cast<std::int64_t (*)()>(game + 0x303830)();
    if (found)
        log_info("SEARCH: music {} -> category {}, folder {}, row {}", id,
                 list->categories[destination.category_index], destination.folder, destination.row);
    return found;
}

void open(Byte* state, Byte* panel) {
    const auto list = view(state);
    if (!list || std::ranges::find(list->categories, 9) == list->categories.end()) return;
    Availability available;
    for (const auto& row : list->rows)
        if (row.all_music() && unsigned(row.id) < available.size()) available.set(row.id);
    auto request = std::make_shared<Request>(catalog, available);
    request->last_frame = GetTickCount64();
    const auto count = show(request);
    if (!count) return;
    active = {state, panel, request};
    log_info("SEARCH: opened with {} songs; {}", count, font_status());
}

// Use the existing AFP clip and touch child. Probe the frame instead of
// calling the game's fatal-on-missing-label animation helper.
bool enable_button(Byte* control) {
    if (!control[0]) return false;
    if (control[1]) return true;
    auto* clip = control + 8;
    auto** table = at<void**>(clip, 0);
    unsigned frame{};
    if (!table || !table[4] || !table[7] || !table[9] ||
        !reinterpret_cast<bool (*)(void*)>(table[4])(clip) ||
        !reinterpret_cast<bool (*)(void*, unsigned*, const char*)>(table[7])(clip, &frame, "loop") ||
        !reinterpret_cast<bool (*)(void*, unsigned)>(table[9])(clip, frame)) return false;
    control[1] = 1;
    return true;
}

void on_touch(Byte* panel) {
    auto* state = scene();
    // The same widget is also used outside the song-selection scene.
    if (__builtin_return_address(0) == game + 0x33f359 && browsing(state, panel)) {
        if (active.request && (active.panel != panel || active.scene != state)) cancel();
        if (!active.request) {
            static bool held;
            const bool key = (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState('F') & 0x8000);
            DWORD pid{};
            if (key && !held) GetWindowThreadProcessId(GetForegroundWindow(), &pid);
            held = key;
            auto* control = panel + button;
            const bool hit = enable_button(control) && !panel[22154] &&
                reinterpret_cast<Byte (*)(void*)>(game + 0x69ab0)(control + 24);
            if (hit || pid == GetCurrentProcessId()) {
                try { open(state, panel); }
                catch (const std::exception& e) { log_warning("SEARCH: {}", e.what()); }
            }
        }
        if (active.request) {
            panel[22154] = 1; // Native release latch: don't pass taps through to the list underneath.
            auto* contact = at<Byte*>(game, 0x304c4690);
            if (active.request->presented) {
                const Touch sample = contact ? Touch{at<float>(contact, 40), at<float>(contact, 44), contact[48] != 0}
                                             : Touch{};
                try { update(sample); }
                catch (...) { cancel(); log_warning("SEARCH: layer update failed"); }
            }
        }
    } else if (active.panel == panel) {
        cancel();
    }
    dispatch(panel);
}

std::int64_t on_controls() {
    if (!active.request) return controls();
    auto* state = scene();
    if (state != active.scene || !browsing(state, active.panel)) {
        cancel();
        return controls();
    }
    if (GetTickCount64() > active.request->last_frame.load() + 1500) {
        log_warning("SEARCH: no Subscreen frame; restoring selection input");
        cancel();
        return 0; // Do not pass pending input through to the list on this frame.
    }
    const int id = active.request->choice.load();
    if (id == Request::waiting) return 0; // No cabinet input while editing; scene and timers still run.
    cancel();
    if (id >= 0) {
        try {
            if (!locate(state, id)) log_warning("SEARCH: music {} no longer available", id);
        } catch (const std::exception& e) { log_warning("SEARCH: {}", e.what()); }
    }
    return 0;
}

std::int64_t on_present() {
    // Composite before the first chain presents: the launcher can sample
    // SMALL from inside the main chain's Present, even in single-window mode.
    composite(game);
    return present();
}

std::int64_t on_release(Byte* panel) {
    if (active.panel == panel) cancel();
    return release_view(panel);
}

bool supported(Byte* base) {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 4096) return false;
    const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (pe->Signature != IMAGE_NT_SIGNATURE || pe->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        pe->FileHeader.TimeDateStamp != 0x69435e80 || pe->OptionalHeader.SizeOfImage != 0x35b68000) return false;
    struct Region { unsigned rva, length; const char* hash; };
    constexpr Region ranges[] = {
        {0x420360, 0x6c, "f8d74b53afecc165adc74770a3af32c8"}, // swap-chain loop
        {0x1a3a14, 5, "94833e387843d38657ee35263cfbcaa3"},
        {0x1a49e2, 0x40, "54973fb34a3e67053cda74ac78771e1a"}, // SMALL viewport and AFP draw
        {0xd46f0, 0x283, "faa61839e1ea4076d015c2ce1890be8e"}, // touch position + down flags
        {0xd3830, 0xf0, "3829508d8c862459563667b316ee7326"},
        {0x69ab0, 0xde, "0bf9b77ae2b8ade6fb0ee0165a2c5a8d"},
        {0x2faaee, 0x3c, "ebcd20f3096d64df219f90242ace646a"},
        {0x33f32d, 0x2c, "2aa11d501d14a06dd727ee6fb83f6186"},
        {0x33f4da, 0x11, "8a096bc3f4d9ccba7df04730f487f16d"},
        {0x2fd190, 0xfe0, "df8e5b9dc13b7fc5789439a31d17f182"},
        {0x3dbe20, 0x21f4, "0d736de9d7cb43532c494b0290995ecf"},
        {0x330e70, 0xc42, "786a58027bfdfd1f69703fe50211c6e1"},
        {0x3332a0, 0x3c8, "10e1191df58e107a61bc738353247e79"},
        {0x3db5e0, 0x1bf, "4cfaef921ba159e2ec995ede9bd5dcb2"},
        {0x3e6f50, 0x4a4, "ec12f867ebed25f3e3d8d103e6746ad1"},
        {0x303280, 0x82, "de1a03dc099222d308b2a133fa7cd3e4"},
        {0x303410, 0x411, "c825aed773cf67057602ae8395488135"},
        {0x303830, 0x6a, "a4b4422f393d425bf5eacc91ccf3f0cf"},
        {0x2fc830, 0x184, "50707b6e4cdb37c71670bce6da881b17"},
    };
    for (const auto& r : ranges) {
        MEMORY_BASIC_INFORMATION page{};
        if (!VirtualQuery(base + r.rva, &page, sizeof(page)) || page.AllocationBase != base ||
            page.State != MEM_COMMIT || (page.Protect & (PAGE_GUARD | PAGE_NOACCESS)) ||
            base + r.rva + r.length > static_cast<Byte*>(page.BaseAddress) + page.RegionSize ||
            MD5()(base + r.rva, r.length) != r.hash) return false;
    }
    return true;
}
} // namespace

void install(Catalog songs) {
    auto* base = reinterpret_cast<Byte*>(GetModuleHandleW(L"gdxg.dll"));
    if (!base || game || songs.empty()) return;
    if (!supported(base)) {
        log_warning("SEARCH inactive: unrecognized M32-007 selection layout");
        return;
    }
    auto entries = std::make_shared<const Catalog>(std::move(songs));
    struct Hook { unsigned rva; void* target; void** original; };
    const Hook hooks[] = {
        {0x420360, (void*)on_present, (void**)&present},
        {0x2fd190, (void*)on_touch, (void**)&dispatch},
        {0x3dbe20, (void*)on_controls, (void**)&controls},
        {0x2fc830, (void*)on_release, (void**)&release_view},
    };
    unsigned created = 0;
    for (const auto& hook : hooks) {
        if (MH_CreateHook(base + hook.rva, hook.target, hook.original) != MH_OK) {
            while (created) MH_RemoveHook(base + hooks[--created].rva);
            log_warning("SEARCH inactive: could not register selection hooks");
            return;
        }
        ++created;
    }
    game = base;
    catalog = std::move(entries);
    log_info("SEARCH: M32-007 Subscreen layer, touch and cursor registered, {} songs", catalog->size());
}
} // namespace song_search

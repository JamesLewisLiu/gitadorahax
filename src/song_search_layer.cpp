#include "song_search_layer.hpp"

#include <algorithm>
#include <cmath>
#include <commctrl.h>

namespace song_search {
namespace {
// Both arrangements follow the two original keyboard loops. Letters are
// supplied here because the AFP has empty text slots, not a character map.
constexpr std::wstring_view keys_abc = L"1234567890QWERTYUIOPASDFGHJKLZXCVBNM";
constexpr std::wstring_view keys_kana = L"あいうえおかきくけこさしすせそたちつてとなにぬねのはひふへほまみむめもやゃゆゅよらりるれろわをんっょ";
constexpr std::wstring_view keys_extra = L"がぎぐげござじずぜぞだぢづでどばびぶべぼぱぴぷぺぽぁぃぅぇぉゔー・★☆.＋－!?/()#&:~_@$";
static_assert(keys_abc.size() == 36 && keys_kana.size() == 50 && keys_extra.size() == 50);
constexpr int choose_row = -100;
std::unique_ptr<Panel> panel;
std::atomic<bool> opened{};

// Standard text input is scoped to the existing game window. Never create
// an editor HWND or take focus away from the game. Thread ownership matters:
// when the presentation HWND belongs to another thread, use foreground keys.
HWND input_window{};
std::array<int, 128> pending{};
size_t pending_count{};
std::array<bool, 256> held{};

int command(WPARAM key) {
    switch (key) {
        case VK_ESCAPE: return dismiss;
        case VK_RETURN: return accept;
        case VK_BACK: return erase;
        case VK_DELETE: return clear;
        case VK_UP: return up;
        case VK_DOWN: return down;
        case VK_PRIOR: return previous;
        case VK_NEXT: return next;
    }
    return 0;
}

LRESULT CALLBACK text_input(HWND hwnd, UINT msg, WPARAM key, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, text_input, id);
        input_window = nullptr;
    }
    if (opened && hwnd == input_window && GetForegroundWindow() == hwnd) {
        int code = 0;
        if (msg == WM_CHAR) {
            if (key >= 32 && key <= 0xffff) code = int(key);
            else if (key == 22) code = paste; // Ctrl+V
        } else if (msg == WM_KEYDOWN) {
            code = command(key);
        }
        if (code) {
            if (pending_count < pending.size()) pending[pending_count++] = code;
            return 0;
        }
    }
    return DefSubclassProc(hwnd, msg, key, lp);
}

bool foreground(HWND hwnd) {
    DWORD pid{};
    return hwnd && GetWindowThreadProcessId(hwnd, &pid) && pid == GetCurrentProcessId();
}

void fallback_keys(Panel& target) {
    const bool ctrl = GetAsyncKeyState(VK_CONTROL) & 0x8000;
    const bool shift = GetAsyncKeyState(VK_SHIFT) & 0x8000;
    for (int key = VK_BACK; key <= VK_OEM_8; ++key) {
        const int cmd = command(key);
        if (!cmd && key != VK_SPACE && !(key >= '0' && key <= '9') && !(key >= 'A' && key <= 'Z') &&
            !(key >= VK_NUMPAD0 && key <= VK_DIVIDE) && !(key >= VK_OEM_1 && key <= VK_OEM_8)) continue;
        const bool pressed = GetAsyncKeyState(key) & 0x8000;
        const bool edge = pressed && !held[key];
        held[key] = pressed;
        if (!edge) continue;
        if (cmd) { target.action(cmd); continue; }
        if (ctrl) { if (key == 'V') target.action(paste); continue; }
        BYTE state[256]{};
        state[VK_SHIFT] = shift ? 0x80 : 0;
        state[VK_NUMLOCK] = 1;
        wchar_t text[4]{};
        const int n = ToUnicode(key, MapVirtualKeyW(key, MAPVK_VK_TO_VSC), state, text, 4, 4);
        for (int i = 0; i < n; ++i) if (text[i] >= 32) target.action(text[i]);
    }
}

std::wstring clipboard() {
    std::wstring result;
    result.reserve(128);
    if (!OpenClipboard(nullptr)) return result;
    if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
        const auto size = std::min<size_t>(128, GlobalSize(data) / sizeof(wchar_t));
        if (auto* chars = static_cast<const wchar_t*>(GlobalLock(data))) {
            for (size_t i = 0; i < size && chars[i]; ++i) if (chars[i] >= 32) result += chars[i];
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
    return result;
}
}

Panel::Panel(std::shared_ptr<Request> req) : request(std::move(req)) {
    set_keys();
    filter();
}

void Panel::set_keys() {
    keys.clear();
    keyboard_pixels.clear();
    auto add = [&](int x, int y, int width, int height, int code) {
        keys.push_back({{x, y + keyboard_y, x + width, y + keyboard_y + height}, code});
    };
    if (keyboard == 0) {
        unsigned i = 0;
        constexpr int lengths[] = {10, 10, 9, 7};
        constexpr int left[] = {13, 13, 52, 91};
        for (int row = 0; row < 4; ++row) {
            const int count = lengths[row];
            for (int col = 0; col < count; ++col)
                add(left[row] + 78 * col, 107 + 70 * row, 76, 66, keys_abc[i++]);
        }
    } else {
        const auto set = keyboard == 1 ? keys_kana : keys_extra;
        for (size_t i = 0; i < set.size(); ++i) {
            const int col = int(i / 5);
            add(13 + col * 77 + (col >= 5 ? 8 : 0), 78 + int(i % 5) * 68, 76, 66, set[i]);
        }
    }
    add(13, 437, 92, 66, layout);
    add(106, 437, 76, 66, L'-');
    add(183, 437, 76, 66, L'.');
    add(260, 437, 76, 66, L' ');
    add(337, 437, 76, 66, clear);
    add(482, 437, 152, 66, erase);
    add(602, 13, 96, 56, accept);
    add(704, 418, 86, 110, dismiss);
    dirty = true;
}

void Panel::filter() {
    results = matches(*request->songs, query, &request->available);
    page = selected = 0;
    dirty = true;
}

void Panel::action(int code) {
    if (!code || request->choice != Request::waiting) return;
    if (code == dismiss) { request->choice = Request::cancelled; return; }
    if (code == layout) { keyboard = (keyboard + 1) % 3; set_keys(); return; }
    if (code == clear || code == erase || code == paste || code > 0) {
        if (code == clear) query.clear();
        else if (code == erase && !query.empty()) {
            if (IS_LOW_SURROGATE(query.back()) && query.size() > 1 && IS_HIGH_SURROGATE(query[query.size()-2]))
                query.pop_back();
            query.pop_back();
        } else if (code == paste) query += clipboard().substr(0, 128 - query.size());
        else if (code > 0 && query.size() < 128) query.push_back(wchar_t(code));
        filter();
        return;
    }
    if (results.empty()) return;
    if (code <= choose_row) {
        const int index = page * rows_per_page + choose_row - code;
        if (index >= int(results.size())) return;
        selected = index;
        code = accept;
    }
    if (code == accept) {
        request->choice = (*request->songs)[results[selected]].id;
        return;
    }
    const int step = code == up ? -1 : code == down ? 1 : code == previous ? -rows_per_page : rows_per_page;
    selected = std::clamp(selected + step, 0, int(results.size()) - 1);
    page = selected / rows_per_page;
    dirty = true;
}

int Panel::hit(float x, float y) const {
    if (!std::isfinite(x) || !std::isfinite(y) || x < 0 || x >= screen_width || y < top || y >= bottom) return 0;
    if (y >= row_y && y < row_y + rows_per_page * row_height) {
        const int row = (int(y) - row_y) / row_height;
        return page * rows_per_page + row < int(results.size()) ? choose_row - row : 0;
    }
    if (y >= 560 && y < 624) {
        if (x >= 14 && x < 244 && page > 0) return previous;
        if (x >= 556 && x < 786 && (page + 1) * rows_per_page < int(results.size())) return next;
    }
    for (const auto& key : keys)
        if (x >= key.box.left && x < key.box.right && y >= key.box.top && y < key.box.bottom) return key.code;
    return 0;
}

void Panel::touch(Touch t) {
    if (t.down && !touching) {
        pressed = hit(t.x, t.y);
        start_y = t.y;
        dirty = true;
    } else if (touching && !t.down && pressed) {
        // On release the game reports NaN, so use the last held position.
        const auto code = pressed;
        pressed = 0;
        action(code);
        dirty = true;
    } else if (touching && t.down && pressed) {
        if (pressed <= choose_row) {
            // Keep tracking a drag across row boundaries, but never select
            // the original row after leaving the screen or turning a page.
            if (!(t.x >= 0 && t.x < screen_width && std::isfinite(t.y))) pressed = 0;
            else if (std::abs(t.y - start_y) >= 45) {
                if (t.y < start_y && (page + 1) * rows_per_page < int(results.size())) action(next);
                if (t.y > start_y && page) action(previous);
                pressed = 0;
            }
        } else if (hit(t.x, t.y) != pressed) {
            pressed = 0;
            dirty = true;
        }
    }
    touching = t.down;
}

bool visible() { return opened.load(); }

size_t show(std::shared_ptr<Request> request) {
    auto next_panel = std::make_unique<Panel>(std::move(request));
    if (next_panel->results.empty()) return 0;
    publish(paint(*next_panel));
    panel = std::move(next_panel);
    panel->dirty = false;
    auto hwnd = GetForegroundWindow();
    if (foreground(hwnd) && GetWindowThreadProcessId(hwnd, nullptr) == GetCurrentThreadId() &&
        SetWindowSubclass(hwnd, text_input, 1, 0)) input_window = hwnd;
    if (!input_window) {
        for (int i = VK_BACK; i <= VK_OEM_8; ++i) held[i] = (GetAsyncKeyState(i) & 0x8000) != 0;
    }
    opened = true;
    return panel->results.size();
}

void update(Touch contact) {
    if (!panel) return;
    if (foreground(GetForegroundWindow())) {
        if (!input_window) fallback_keys(*panel);
        for (size_t i = 0; i < pending_count; ++i) panel->action(pending[i]);
    }
    pending_count = 0;
    panel->touch(contact);
    if (panel->dirty && panel->request->choice == Request::waiting) {
        publish(paint(*panel));
        panel->dirty = false;
    }
}

void hide() {
    opened = false;
    if (input_window) RemoveWindowSubclass(input_window, text_input, 1);
    input_window = nullptr;
    pending_count = 0;
    publish(nullptr);
    panel.reset();
}
} // namespace song_search

#pragma once

#include "song_search.hpp"
#include <windows.h>
#include <array>

namespace song_search {
// Native SMALL coordinates, independent of Spice's overlay location and scaling.
constexpr int screen_width = 800, screen_height = 1280;
constexpr int top = 92, keyboard_y = 632, bottom = keyboard_y + 540;
constexpr int row_y = 152, row_height = 80, rows_per_page = 5;
struct Touch { float x, y; bool down; };
struct Key { RECT box; int code; };
enum Command : int { clear = -1, erase = -2, layout = -3, accept = -4, dismiss = -5,
                     previous = -6, next = -7, up = -8, down = -9, paste = -10 };

struct Panel {
    std::shared_ptr<Request> request;
    std::wstring query;
    std::vector<size_t> results;
    std::vector<Key> keys;
    // Current layout without pressed keys or query text. Discard on hide.
    std::vector<std::uint32_t> keyboard_pixels;
    int selected = 0, page = 0, keyboard = 0;
    int pressed = 0;
    bool touching = true; // consume the touch that opened SEARCH until release
    bool dirty = true;
    float start_y = 0;
    explicit Panel(std::shared_ptr<Request> req);
    void set_keys();
    void filter();
    void action(int code);
    void touch(Touch t);
    int hit(float x, float y) const;
};

struct Frame {
    std::array<std::uint32_t, screen_width * (bottom - top)> pixels;
    std::shared_ptr<Request> request;
};
std::shared_ptr<Frame> paint(Panel& panel);
void publish(std::shared_ptr<Frame> frame);
void composite(std::uint8_t* image) noexcept;
void update(Touch touch);
void hide();
} // namespace song_search

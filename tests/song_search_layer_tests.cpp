#include "song_search_layer.hpp"
#include "song_search_text.hpp"

#include <algorithm>

#include <cassert>
#include <cmath>

using namespace song_search;

// Exercise the same hit boxes, touch state and filtering as the live layer
// without requiring a desktop window, GPU, game assets or a running game.
namespace song_search {
void publish(std::shared_ptr<Frame>) {}
}

static Panel open_panel() {
    auto songs = std::make_shared<Catalog>();
    for (int id = 100; id < 112; ++id)
        songs->push_back(song(id, id == 104 ? "アサ" : "Title", "Artist", "", ""));
    Availability available;
    available.set();
    auto request = std::make_shared<Request>(songs, available);
    Panel panel(request);
    panel.touch({160, 190, true});
    panel.touch({160, 190, true});
    panel.touch({NAN, NAN, false});
    assert(request->choice == Request::waiting && panel.results.size() == 12);
    return panel;
}

static void tap(Panel& panel, float x, float y) {
    panel.touch({x, y, true});
    panel.touch({x, y, true});
    panel.touch({NAN, NAN, false});
}

static void test_text(bool require_game_fonts) {
    // The ordinary test runs without a game installation. Use --game-fonts
    // from a 007 contents directory to require verified TTC faces as well.
    if (require_game_fonts)
        assert(font_status() == "body=DFGHSGothic-W5, titles=DFGHSGothic-W7, keys=DFGHSGothic-W7");
    TextLayer layer;
    std::vector<std::uint32_t> pixels(screen_width * 64);
    auto draw = [&](std::wstring_view text, int width, TextStyle style, bool tail = false) {
        std::fill(pixels.begin(), pixels.end(), 0);
        return layer.draw(reinterpret_cast<std::uint8_t*>(pixels.data()),
            {9, top + 2, 9 + width, top + 62}, text, style, RGB(255, 255, 255), DT_LEFT, tail);
    };
    for (auto style : {TextStyle::artist, TextStyle::label, TextStyle::title, TextStyle::input,
             TextStyle::heading, TextStyle::key}) {
        const int width = draw(L"GITADORA 012 / 検索", 350, style);
        assert(width > 0 && width <= 350);
        assert(std::any_of(pixels.begin(), pixels.end(), [](auto v) { return v && v < 0xffffff; }));
    }
    const int suffix = draw(L"123", 300, TextStyle::input);
    assert(draw(L"123", suffix, TextStyle::input) == suffix);
    const auto reference = pixels;
    assert(draw(L"漢字ABC123", suffix, TextStyle::input, true) == suffix);
    assert(pixels == reference); // measured caret and actual visible suffix agree
    assert(draw(L"Aゔ测试한ABCDEFGHIJKLMNOP", 96, TextStyle::title) <= 96);
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < screen_width; ++x)
            if (x < 9 || x >= 105 || y < 2 || y >= 62) assert(!pixels[y*screen_width+x]);
    if (require_game_fonts) {
        draw(L"う", 76, TextStyle::key);
        const auto plain = pixels;
        draw(L"ゔ", 76, TextStyle::key);
        assert(pixels != plain && std::any_of(pixels.begin(), pixels.end(), [](auto v) { return v; }));
    }
}

int main(int argc, char** argv) {
    test_text(argc == 2 && std::string_view(argv[1]) == "--game-fonts");
    auto p = open_panel();
    const auto frame = paint(p);
    assert(frame->request == p.request && frame->pixels.size() == 800 * 1080);
    // A published frame must never be changed by the next touch or redraw.
    assert(std::all_of(frame->pixels.begin(), frame->pixels.end(),
        [](auto v) { return (v >> 24) == 255; }));
    p.pressed = 'A';
    const auto pressed = paint(p);
    assert(pressed->pixels != frame->pixels);
    p.pressed = 0;
    p.query = L"long input";
    assert(paint(p)->pixels != frame->pixels);
    p.query.clear();
    assert(paint(p)->pixels == frame->pixels);
    p.action(layout);
    assert(p.keyboard_pixels.empty() && paint(p)->pixels != frame->pixels);
    p.action(layout);
    p.action(layout);
    assert(paint(p)->pixels == frame->pixels);
    assert(!p.hit(NAN, 175) && !p.hit(55, NAN) && !p.hit(-1, 100) && !p.hit(50, 1172));
    assert(p.keys.size() == 36 + 8 && p.hit(95, 955) == L'Z' && p.hit(620, 955) == L'M');
    p.touch({51, 772, true});
    p.touch({135, 772, true}); // Leaving a key cancels, rather than inserting either letter.
    p.touch({NAN, NAN, false});
    assert(p.query.empty());
    tap(p, 51, 772);
    tap(p, 753, 772);
    tap(p, 207, 772);
    assert(p.query == L"103");
    tap(p, 558, 1102);
    tap(p, 285, 772);
    assert(p.query == L"104" && p.results == std::vector<size_t>{4});
    tap(p, 150, 270); // empty row
    assert(p.request->choice == Request::waiting);
    tap(p, 650, 670);
    assert(p.request->choice == 104);
    tap(p, 750, 1100);
    assert(p.request->choice == 104);

    p = open_panel();
    tap(p, 59, 1102);
    assert(p.keys.size() == 50 + 8);
    tap(p, 51, 743);
    tap(p, 205, 743);
    assert(p.query == L"あさ" && p.results == std::vector<size_t>{4});
    tap(p, 59, 1102);
    tap(p, 51, 743);
    assert(p.query == L"あさが" && p.results.empty());
    const auto empty = paint(p);
    assert(frame->pixels != empty->pixels);
    tap(p, 650, 670);
    tap(p, 150, 190);
    assert(p.request->choice == Request::waiting);
    tap(p, 375, 1102);
    tap(p, 59, 1102);
    assert(p.query.empty() && p.keyboard == 0 && p.results.size() == 12);
    tap(p, 750, 1100);
    assert(p.request->choice == Request::cancelled);

    p = open_panel();
    tap(p, 660, 580);
    assert(p.page == 1 && p.selected == 5);
    tap(p, 160, 580);
    assert(p.page == 0 && p.selected == 0);
    p.touch({300, 320, true});
    p.touch({300, 303, true}); // slow drag across the boundary between rows 2/3
    p.touch({300, 264, true});
    p.touch({300, 186, true});
    p.touch({NAN, NAN, false});
    assert(p.page == 1 && p.request->choice == Request::waiting);
    tap(p, 660, 580);
    assert(p.page == 2 && !p.hit(660, 580));
    tap(p, 150, 270);
    assert(p.request->choice == 111);

    p = open_panel();
    p.action(next);
    p.action(down);
    p.action(up);
    p.action(previous);
    assert(p.page == 0 && p.selected == 0);
    p.action(down);
    p.action(accept);
    assert(p.request->choice == 101);
}

#pragma once

#include <atomic>
#include <bitset>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace song_search {
struct Song {
    int id;
    std::wstring title, artist, title_key, artist_key, number;
};
using Catalog = std::vector<Song>;
using Availability = std::bitset<32768>;
Song song(int id, std::string_view title, std::string_view artist,
          std::string_view title_ascii, std::string_view artist_ascii);
std::vector<size_t> matches(const Catalog& songs, std::wstring_view query,
                            const Availability* available = nullptr);

// The first eleven bytes of each live DELTA selection row. The other fields
// (including level variants, chart data and pointers) belong to the game.
struct Row {
    std::uint8_t type, unused;
    std::uint16_t flags;
    int id;
    std::uint8_t enabled, reserved, level_variant;
    std::uint8_t rest[117];
    bool music() const { return (type == 1 || type == 2) && enabled && id >= 0; }
    bool all_music() const { return music() && !level_variant && !(flags & 0x80); }
};
static_assert(sizeof(Row) == 128);
struct View {
    std::span<const Row> rows;
    std::span<const std::int16_t> visible;
    std::span<const int> categories;
    std::span<const std::uint8_t> enabled_folders;
    int category_index, folder, cursor;
};
struct Target { int category_index, folder, row; };
using Excluded = std::uint8_t (*)(int row, int category, int folder);
std::optional<Target> resolve(const View& list, int id, Excluded excluded, bool all_only = false);

struct Request {
    static constexpr int waiting = -1, cancelled = -2;
    // The catalog is immutable after loading. Only the availability mask
    // belongs to a particular visit to song select.
    std::shared_ptr<const Catalog> songs;
    Availability available;
    std::atomic<int> choice{waiting};
    std::atomic<bool> presented{};
    std::atomic<std::uint64_t> last_frame{};
};
size_t show(std::shared_ptr<Request> request);
bool visible();
void install(Catalog songs);
} // namespace song_search

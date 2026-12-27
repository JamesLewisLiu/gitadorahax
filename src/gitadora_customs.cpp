#include "gitadora_customs.hpp"
#include "game_font.hpp"
#ifdef _WIN64
#include "hyper_random.hpp"
#include "playlog.hpp"
#include "song_search.hpp"
#include "premium_history.hpp"
#include "premium_layout.hpp"
#include "premium_config.hpp"
#include "premium_transfer.hpp"
#endif

#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <vector>

#include "3rd_party/rapidxml.hpp"
#include "3rd_party/rapidxml_print.hpp"
#include "3rd_party/MinHook.h"
#include "3rd_party/libsquish/squish.h"
#include "3rd_party/lodepng.h"
#include "avs.hpp"
#include "log.hpp"
#include "texbin.hpp"

namespace {
namespace fs = std::filesystem;
using Node = rapidxml::xml_node<char>;
using Document = rapidxml::xml_document<char>;
using Routes = std::map<istring, istring>;

constexpr auto mdb_path = "product/xml/mdb_gw_delta.xml";
constexpr auto notes_path = "product/xml/notes_info.xml";
constexpr auto phrase_path = "product/xml/phrase_address_list.xml";
constexpr auto customs_path = "./customs";
constexpr auto cache_path = "./customs/_cache";
thread_local bool legacy_cache = false;
constexpr size_t max_file_size = 64 * 1024 * 1024;
constexpr size_t max_original_archive_size = 256 * 1024 * 1024;
constexpr size_t level_count = 5;
constexpr size_t part_count = 3;
constexpr size_t master_level = level_count - 1;
constexpr int edit_start = 10000;
constexpr int original_start = 20000;
constexpr int max_custom_id = INT16_MAX;
enum class PackKind { replacement, edit, original, omnimix };
constexpr unsigned format_display_text_rva = 0x1e8df0;
constexpr unsigned copy_game_profile_rva = 0x4774f0;
constexpr unsigned select_saved_song_rva = 0x3de050;

Routes routes;
Routes option_routes;
Routes edit_member_names;
struct MasterOverride {
    std::shared_ptr<const std::string> chart;
    std::optional<istring> merged;
    bool attempted = false;
};
using MasterOverrides = std::map<istring, MasterOverride>;
MasterOverrides master_overrides;
std::mutex master_mutex;
std::map<int, int> edit_artwork;
std::map<int, std::string> edit_titles;
struct SongText {
    std::string title;
    std::string artist;
    fs::path cover;
};
std::map<int, SongText> original_customs;
thread_local int loading_original_art = 0;
uintptr_t edit_module_base = 0;
std::mutex reported_mutex;
std::set<istring> reported;

void require(bool valid, std::string message) {
    if (!valid)
        throw std::runtime_error(std::move(message));
}

bool path_exists(const fs::path& path) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES)
        return true;
    const auto error = GetLastError();
    require(error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND,
        "could not inspect " + path.generic_string());
    return false;
}

void check_path(const fs::path& path, bool directory) {
    const auto attr = GetFileAttributesW(path.c_str());
    require(attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT) == 0 &&
            ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0) == directory,
        "missing or invalid " + path.generic_string());
}

std::vector<fs::directory_entry> package_entries(const fs::path& root) {
    std::vector<fs::directory_entry> entries;
    try {
        if (!path_exists(root))
            return entries;
        check_path(root, true);
        for (const auto& entry : fs::directory_iterator(root)) {
            const auto filename = entry.path().filename().native();
            if ((filename.size() == 4 || filename.size() == 5) &&
                std::all_of(filename.begin(), filename.end(), [](auto ch) { return ch >= L'0' && ch <= L'9'; }))
                entries.push_back(entry);
        }
    } catch (const std::runtime_error& e) {
        log_warning("Customs could not finish scanning {}: {}", root.generic_string(), e.what());
    }
    return entries;
}

std::string read_file(const fs::path& path, size_t max_size = max_file_size) {
    check_path(path, false);
    const auto size = fs::file_size(path);
    require(size > 0 && size <= max_size, "invalid size: " + path.generic_string());
    std::ifstream file(path, std::ios::binary);
    std::string contents(static_cast<size_t>(size), '\0');
    file.read(contents.data(), contents.size());
    require(file && file.peek() == std::char_traits<char>::eof(),
        "could not read " + path.generic_string());
    return contents;
}

int artwork_id(int id) {
    const auto alias = edit_artwork.find(id);
    return alias == edit_artwork.end() ? id : alias->second;
}

class OriginalArtworkLoad {
public:
    explicit OriginalArtworkLoad(int id) : previous(loading_original_art) {
        loading_original_art = id;
    }
    ~OriginalArtworkLoad() {
        loading_original_art = previous;
    }
private:
    int previous;
};

std::string original_art_path(int id, std::string_view kind = "jk") {
    return fmt::format("customs_art/img_{}{:04}.tex", kind, id);
}

template <unsigned Rva>
int64_t (*upload_art)(unsigned, int) = nullptr;
template <unsigned Rva>
int64_t edit_upload_art(unsigned texture, int id) {
    if (original_customs.contains(id)) {
        // A valid stock argument keeps the original path builder and upload
        // code working. Its AVS texture reads are redirected for this call only.
        const OriginalArtworkLoad load(id);
        return upload_art<Rva>(texture, 0);
    }
    return upload_art<Rva>(texture, artwork_id(id));
}

template <unsigned Rva>
int64_t (*read_art)(int) = nullptr;
template <unsigned Rva>
int64_t edit_read_art(int id) {
    if (original_customs.contains(id)) {
        const OriginalArtworkLoad load(id);
        return read_art<Rva>(0);
    }
    return read_art<Rva>(artwork_id(id));
}

template <unsigned Rva>
int64_t (*art_path)(char*, uintptr_t, int) = nullptr;
template <unsigned Rva>
int64_t edit_art_path(char* dest, uintptr_t size, int id) {
    if (original_customs.contains(id)) {
        constexpr auto kind = Rva == 0x1bcdf0 ? "jk" : Rva == 0x1bca80 ? "id" : "at";
        const auto path = "/data/" + original_art_path(id, kind);
        return static_cast<uint32_t>(std::snprintf(dest, 64, "%s", path.c_str()));
    }
    return art_path<Rva>(dest, size, artwork_id(id));
}

int (*format_display_text)(char*, const char*, int) = nullptr;
int edit_format_display_text(char* output, const char* input, int id) {
    const auto caller = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    const auto* title = gitadora_customs_title(caller - edit_module_base, id);
    return format_display_text(output, title ? title : input, id);
}

int64_t (*copy_game_profile)(void*, unsigned) = nullptr;
int64_t edit_copy_game_profile(void* dest, unsigned size) {
    const auto result = copy_game_profile(dest, size);
    // The verified gametop getter copies the three consecutive S32 playinfo fields.
    constexpr size_t last_selection_offset = 0x3138;
    std::array<int, 3> selection{};
    if (dest && size >= last_selection_offset + sizeof(selection)) {
        std::memcpy(selection.data(), static_cast<const unsigned char*>(dest) + last_selection_offset,
            sizeof(selection));
        const auto [folder, song, chart] = selection;
        log_info("Customs profile last selection: song {}, category {}, chart {}", song, folder, chart);
    }
    return result;
}

int64_t (*select_saved_song)(void*, int, int) = nullptr;
int64_t edit_select_saved_song(void* rows, int part, int difficulty) {
    constexpr unsigned selection_state_rva = 0x8f5008;
    constexpr unsigned song_rows_offset = 0x101b8;
    constexpr unsigned saved_song_offset = 0x2a8;
    constexpr unsigned saved_special_offset = 0x2b0;
    constexpr unsigned find_saved_song_rva = 0x3304d0;
    constexpr int special_song_offset = 9000;

    auto* state = *reinterpret_cast<unsigned char**>(edit_module_base + selection_state_rva);
    if (state && rows == state + song_rows_offset && state[saved_special_offset] == 1) {
        int decoded_id;
        std::memcpy(&decoded_id, state + saved_song_offset, sizeof(decoded_id));
        if (decoded_id >= edit_start - special_song_offset && decoded_id <= max_custom_id - special_song_offset) {
            const int id = decoded_id + special_song_offset;
            if (edit_artwork.contains(id) || original_customs.contains(id)) {
                const auto find_song = reinterpret_cast<int (*)(int, int)>(edit_module_base + find_saved_song_rva);
                // The game decodes IDs >= 9000 as special rows. Preserve any native match
                // and recover the custom song only when its ordinary row is available.
                if (find_song(decoded_id, 1) < 0 && find_song(id, 0) >= 0) {
                    std::memcpy(state + saved_song_offset, &id, sizeof(id));
                    state[saved_special_offset] = 0;
                    if (edit_artwork.contains(id))
                        log_info("Customs restored saved EDIT song {}", id);
                    else
                        log_info("Customs restored saved original song {}", id);
                }
            }
        }
    }
    return select_saved_song(rows, part, difficulty);
}

unsigned char* verified_game() {
    const auto module = GetModuleHandleW(L"gdxg.dll");
    wchar_t module_path[MAX_PATH]{};
    const auto name_len = module ? GetModuleFileNameW(module, module_path, MAX_PATH) : 0;
    require(name_len > 0 && name_len < MAX_PATH &&
            MD5()(read_file(module_path)) == "5b457ec0805b304ebefa94293d050ff0",
        "GITADORA native hooks require the verified M32-007 gdxg.dll");
    return reinterpret_cast<unsigned char*>(module);
}

void extend_native_song_ids() {
    auto* base = verified_game();
    // These immediates extract the song ID from M32-007's packed selection
    // word. Its flags start above bit 14 and the audio preloader takes S16.
    // Leave the unrelated 14-bit animation and session combo fields alone.
    constexpr std::array<unsigned, 18> masks{
        0x255d1d, 0x25617c, 0x339e56, 0x33a14c, 0x33a593, 0x33a63e,
        0x33b0f5, 0x33b19e, 0x33b225, 0x33b2a5, 0x33b75f, 0x33bec1,
        0x33bff5, 0x33c158, 0x33c21a, 0x33c299, 0x33c6eb, 0x340641,
    };
    constexpr uint32_t stock_mask = 0x3fff;
    constexpr uint32_t expanded_mask = max_custom_id;
    for (const auto rva : masks) {
        uint32_t value;
        std::memcpy(&value, base + rva, sizeof(value));
        require(value == stock_mask, fmt::format("unexpected packed song ID mask at +0x{:x}", rva));
    }

    auto* first = base + masks.front();
    constexpr size_t length = masks.back() - masks.front() + sizeof(stock_mask);
    MEMORY_BASIC_INFORMATION pages{};
    require(VirtualQuery(first, &pages, sizeof(pages)) != 0 &&
            reinterpret_cast<uintptr_t>(first) - reinterpret_cast<uintptr_t>(pages.BaseAddress) +
                length <= pages.RegionSize, "packed song ID masks span different code protections");
    DWORD protection, unused;
    require(VirtualProtect(first, length, PAGE_EXECUTE_READWRITE, &protection) != 0,
        "could not make the packed song ID masks writable");
    const auto write_masks = [&](uint32_t mask) {
        for (const auto rva : masks)
            std::memcpy(base + rva, &mask, sizeof(mask));
        return FlushInstructionCache(GetCurrentProcess(), first, length) != 0;
    };
    if (!write_masks(expanded_mask) || !VirtualProtect(first, length, protection, &unused)) {
        write_masks(stock_mask);
        VirtualProtect(first, length, protection, &unused);
        throw std::runtime_error("could not update the packed song ID masks");
    }
    log_info("Customs extended packed song IDs to {}", max_custom_id);
}

void prepare_edit_hooks() {
    auto* base = verified_game();
    struct Binding {
        unsigned offset;
        LPVOID replacement;
        LPVOID* original;
    };
    // Keep stock texture aliases for views that still use them.
    const std::array hooks{
        Binding{0x1bcb20, (LPVOID)edit_upload_art<0x1bcb20>, (LPVOID*)&upload_art<0x1bcb20>},
        Binding{0x1bccc0, (LPVOID)edit_read_art<0x1bccc0>, (LPVOID*)&read_art<0x1bccc0>},
        Binding{0x1bcdf0, (LPVOID)edit_art_path<0x1bcdf0>, (LPVOID*)&art_path<0x1bcdf0>},
        Binding{0x1bc7b0, (LPVOID)edit_upload_art<0x1bc7b0>, (LPVOID*)&upload_art<0x1bc7b0>},
        Binding{0x1bc950, (LPVOID)edit_read_art<0x1bc950>, (LPVOID*)&read_art<0x1bc950>},
        Binding{0x1bca80, (LPVOID)edit_art_path<0x1bca80>, (LPVOID*)&art_path<0x1bca80>},
        Binding{0x1bc440, (LPVOID)edit_upload_art<0x1bc440>, (LPVOID*)&upload_art<0x1bc440>},
        Binding{0x1bc5e0, (LPVOID)edit_read_art<0x1bc5e0>, (LPVOID*)&read_art<0x1bc5e0>},
        Binding{0x1bc710, (LPVOID)edit_art_path<0x1bc710>, (LPVOID*)&art_path<0x1bc710>},
        Binding{format_display_text_rva, (LPVOID)edit_format_display_text, (LPVOID*)&format_display_text},
    };
    edit_module_base = reinterpret_cast<uintptr_t>(base);
    size_t installed = 0;
    for (const auto& hook : hooks) {
        if (MH_CreateHook(base + hook.offset, hook.replacement, hook.original) != MH_OK) {
            for (size_t i = 0; i < installed; ++i)
                MH_RemoveHook(base + hooks[i].offset);
            throw std::runtime_error(fmt::format("could not install EDIT hook +0x{:x}", hook.offset));
        }
        ++installed;
    }
    if (MH_CreateHook(base + copy_game_profile_rva, (LPVOID)edit_copy_game_profile,
            (LPVOID*)&copy_game_profile) != MH_OK)
        log_warning("Could not hook EDIT profile diagnostics");
    if (MH_CreateHook(base + select_saved_song_rva, (LPVOID)edit_select_saved_song,
            (LPVOID*)&select_saved_song) != MH_OK)
        log_warning("Could not hook saved EDIT song selection");
}

void write_atomic(const fs::path& path, std::string_view bytes) {
    auto temp = path;
    temp += ".tmp-" + std::to_string(GetCurrentProcessId());
    check_path(path.parent_path(), true);
    if (path_exists(temp))
        check_path(temp, false);
    try {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), bytes.size());
        out.close();
        require(static_cast<bool>(out), "could not write " + temp.generic_string());
        if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("could not publish " + path.generic_string() +
                                     " (Windows " + std::to_string(GetLastError()) + ")");
    } catch (...) {
        DeleteFileW(temp.c_str());
        throw;
    }
}

bool file_matches(const fs::path& path, std::string_view bytes) {
    if (!path_exists(path))
        return false;
    check_path(path, false);
    if (fs::file_size(path) != bytes.size())
        return false;
    std::ifstream input(path, std::ios::binary);
    if (!input)
        return false;
    const size_t capacity = std::min<size_t>(bytes.size(), 64 * 1024);
    auto buffer = std::make_unique_for_overwrite<char[]>(capacity);
    while (!bytes.empty()) {
        const size_t chunk = std::min(bytes.size(), capacity);
        if (!input.read(buffer.get(), chunk) || std::memcmp(buffer.get(), bytes.data(), chunk) != 0)
            return false;
        bytes.remove_prefix(chunk);
    }
    return input.peek() == std::char_traits<char>::eof() && !input.bad();
}

istring snapshot(const std::string& bytes, const std::string& name) {
    const auto target = fmt::format("{}/{}-{}", legacy_cache ? "./omnimix/_cache" : cache_path, MD5()(bytes), name);
    const fs::path path(target);
    if (file_matches(path, bytes))
        return istring(target.c_str());
    write_atomic(path, bytes);
    return istring(target.c_str());
}

#ifdef _WIN64
void prepare_fuzz_options();

void prepare_hyper_options(bool fuzz) {
    if (fuzz) return prepare_fuzz_options();
    Routes pending;
    int languages = 0;
    for (const char* code : {"en", "ja", "ko"}) {
        const auto filename = fmt::format("afp_custom_10_s_{}.ifs", code);
        const auto name = "product/afp/language/" + filename;
        const auto path = fs::path("data") / name;
        if (!path_exists(path)) continue;
        const auto bytes = hyper_random::options(code, read_file(path, 1024 * 1024));
        ++languages;
        if (bytes.empty()) continue;
        fs::create_directory(customs_path);
        check_path(customs_path, true);
        fs::create_directory(cache_path);
        check_path(cache_path, true);
        pending.emplace(istring(name), snapshot(bytes, filename));
    }
    require(languages > 0, "missing DELTA language packs");
    log_info("HYPER RANDOM: {} language packs verified, {} cache overlays", languages, pending.size());
    option_routes.swap(pending);
}
#endif

void prepare_edit_thumbnails(const std::map<int, int>& aliases, Routes& planned) {
    constexpr auto folder = "product/d3/model";
    std::map<istring, istring> pending;
    for (const auto& [id, base_id] : aliases) {
        pending.emplace(istring(fmt::format("IMG_JKB{:04}", id)),
            istring(fmt::format("IMG_JKB{:04}", base_id)));
    }

    std::error_code error;
    const auto source = fs::path("data") / folder;
    for (fs::directory_iterator entries(source, error), end; entries != end && !error;
         entries.increment(error)) {
        const auto filename = entries->path().filename();
        const auto native_name = filename.native();
        if (!native_name.starts_with(L"tex_img_jkb") || !native_name.ends_with(L".bin"))
            continue;
        try {
            auto bytes = read_file(entries->path());
            if (std::none_of(pending.begin(), pending.end(), [&](const auto& item) {
                return bytes.find(item.second.c_str()) != std::string::npos;
            }))
                continue;
            std::istringstream input(std::move(bytes), std::ios::binary);
            auto atlas = Texbin::from_stream(input);
            require(atlas.has_value(), "could not read the original thumbnail archive");
            std::vector<istring> added;
            for (const auto& [target, original] : pending) {
                if (atlas->images.contains(target) || atlas->rects.contains(target))
                    continue;
                const auto rect = atlas->rects.find(original);
                const auto image = atlas->images.find(original);
                if (rect == atlas->rects.end() && image == atlas->images.end())
                    continue;
                // Some stock names are registered as both an image and a rectangle.
                if (rect != atlas->rects.end())
                    atlas->rects.emplace(target, rect->second);
                if (image != atlas->images.end())
                    atlas->images.emplace(target, image->second);
                added.push_back(target);
            }
            if (added.empty())
                continue;
            std::ostringstream output(std::ios::binary);
            require(atlas->write(output), "could not write the EDIT thumbnail archive");
            const auto name = filename.string();
            planned.emplace(istring(fmt::format("{}/{}", folder, name)),
                snapshot(std::move(output).str(), name));
            for (const auto& target : added) {
                log_info("Customs thumbnail {} reuses {} in {}", target, pending.at(target), name);
                pending.erase(target);
            }
            if (pending.empty())
                break;
        } catch (const std::exception& e) {
            log_warning("Customs thumbnails skipped for {}: {}", filename.generic_string(), e.what());
        }
    }
    for (const auto& [target, original] : pending)
        log_warning("Customs thumbnail {} has no usable stock entry {}", target, original);
}

std::vector<uint8_t> resize_cover(const std::vector<uint8_t>& pixels, unsigned width,
    unsigned height, unsigned size) {
    const auto side = std::min(width, height);
    const auto left = (width - side) / 2;
    const auto top = (height - side) / 2;
    const auto coordinate = [side, size](unsigned i) {
        return std::clamp((i + 0.5) * side / size - 0.5, 0.0, double(side - 1));
    };
    std::vector<uint8_t> result(size * size * 4);
    for (unsigned y = 0; y < size; ++y) {
        const auto sy = coordinate(y);
        const auto y0 = static_cast<unsigned>(sy);
        const auto y1 = std::min(y0 + 1, side - 1);
        for (unsigned x = 0; x < size; ++x) {
            const auto sx = coordinate(x);
            const auto x0 = static_cast<unsigned>(sx);
            const auto x1 = std::min(x0 + 1, side - 1);
            const auto sample = [&](unsigned px, unsigned py, unsigned c) {
                return pixels[((top + py) * width + left + px) * 4 + c];
            };
            for (unsigned c = 0; c < 4; ++c) {
                const auto a = std::lerp(sample(x0, y0, c), sample(x1, y0, c), sx - x0);
                const auto b = std::lerp(sample(x0, y1, c), sample(x1, y1, c), sx - x0);
                result[(y * size + x) * 4 + c] = static_cast<uint8_t>(std::lerp(a, b, sy - y0) + 0.5);
            }
        }
    }
    return result;
}

std::string render_song_text(std::string_view utf8, int height, const wchar_t* face,
    int width = 628, bool centered = false) {
    // The game uploads fixed-size result textures. Draw each alpha texel from
    // eight by eight monochrome samples so coverage is independent of GDI smoothing.
    constexpr int samples = 8;
    const int sample_width = width * samples;
    const int sample_stride = (sample_width + 31) / 32 * 4;
    const auto text_length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
        static_cast<int>(utf8.size()), nullptr, 0);
    require(utf8.empty() || text_length > 0, "invalid UTF-8 in song text");
    std::wstring text(text_length, L'\0');
    if (text_length)
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
            static_cast<int>(utf8.size()), text.data(), text_length);
    std::string result(64 + width * height * 4, '\0');
    constexpr char header[] =
        "TXDT\x00\x01\x02\x00\x00\x01\x02\x00\x00\x00\x00\x00"
        "\x02\x74\x00\x00\x11\x11\x10\x10";
    std::memcpy(result.data(), header, sizeof(header) - 1);
    result[13] = static_cast<char>(result.size() >> 16);
    result[14] = static_cast<char>(result.size() >> 8);
    result[15] = static_cast<char>(result.size());
    result[16] = static_cast<char>(width >> 8);
    result[17] = static_cast<char>(width);
    result[19] = static_cast<char>(height);
    result[47] = 3;
    if (!text_length)
        return result;

    auto dc_cleanup = [](HDC dc) { DeleteDC(dc); };
    auto object_cleanup = [](HGDIOBJ object) { DeleteObject(object); };
    const std::unique_ptr<std::remove_pointer_t<HDC>, decltype(dc_cleanup)>
        dc(CreateCompatibleDC(nullptr), dc_cleanup);
    require(static_cast<bool>(dc), "could not create a song text drawing context");
    const int sample_height = height * samples;
    struct {
        BITMAPINFOHEADER header;
        RGBQUAD palette[2];
    } info{
        {sizeof(BITMAPINFOHEADER), sample_width, -sample_height, 1, 1, BI_RGB},
        {{0, 0, 0, 0}, {255, 255, 255, 0}},
    };
    void* bits = nullptr;
    const std::unique_ptr<std::remove_pointer_t<HBITMAP>, decltype(object_cleanup)>
        bitmap(CreateDIBSection(dc.get(), reinterpret_cast<BITMAPINFO*>(&info), DIB_RGB_COLORS,
            &bits, nullptr, 0), object_cleanup);
    require(bitmap && bits, "could not allocate song text pixels");
    const auto previous_bitmap = SelectObject(dc.get(), bitmap.get());
    require(previous_bitmap != nullptr && previous_bitmap != HGDI_ERROR,
        "could not select song text bitmap");
    std::memset(bits, 0, sample_stride * sample_height);
    SetBkMode(dc.get(), TRANSPARENT);
    SetTextColor(dc.get(), RGB(255, 255, 255));
    bool drawn = false;
    for (int size = height - 4; size >= 10; --size) {
        const std::unique_ptr<std::remove_pointer_t<HFONT>, decltype(object_cleanup)> font(
            CreateFontW(-size * samples, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, NONANTIALIASED_QUALITY,
                DEFAULT_PITCH, face), object_cleanup);
        if (!font)
            break;
        const auto old_font = SelectObject(dc.get(), font.get());
        SIZE bounds{};
        if (GetTextExtentPoint32W(dc.get(), text.data(), text_length, &bounds) &&
            (bounds.cx <= sample_width - 8 * samples || size == 10)) {
            const auto y = std::max(0, (sample_height - static_cast<int>(bounds.cy)) / 2);
            const int x = centered ? (sample_width - bounds.cx) / 2 : 4 * samples;
            drawn = TextOutW(dc.get(), x, y, text.data(), text_length);
        }
        SelectObject(dc.get(), old_font);
        if (drawn)
            break;
    }
    GdiFlush();
    SelectObject(dc.get(), previous_bitmap);
    require(drawn, "could not draw song title or artist");

    const auto mask = static_cast<const uint8_t*>(bits);
    for (int y = 0; y < height; ++y) {
        const auto rows = mask + y * samples * sample_stride;
        for (int x = 0; x < width; ++x) {
            int coverage = 0;
            for (int dy = 0; dy < samples; ++dy)
                coverage += std::popcount(rows[dy * sample_stride + x]);
            constexpr int area = samples * samples;
            result[64 + (y * width + x) * 4 + 3] =
                static_cast<char>((coverage * 255 + area / 2) / area);
        }
    }
    return result;
}

#ifdef _WIN64
// FUZZ-UP has no CUS_IC0703. Add a white 162 x 26 caption matching its
// other RANDOM rectangles in a new texture, without repacking stock pixels.
void prepare_fuzz_options() {
    constexpr unsigned width = 164, height = 28;
    const auto text = render_song_text("HYPER RANDOM", height, L"Arial Narrow", width, true);
    std::vector<uint8_t> pixels(width * height * 4, 255);
    for (size_t i = 3; i < pixels.size(); i += 4) pixels[i] = text[64 + i];
    std::vector<uint8_t> texture(64 + width * height);
    constexpr char header[] =
        "TDXT\x00\x00\x01\x00\x00\x01\x01\x00\x00\x00\x00\x00"
        "\xa4\x00\x1c\x00\x1a\x10\x22\x11";
    std::memcpy(texture.data(), header, sizeof(header) - 1);
    const uint32_t size = static_cast<uint32_t>(texture.size());
    std::memcpy(texture.data() + 12, &size, sizeof(size));
    texture[44] = 3;
    squish::CompressImage(pixels.data(), width, height, texture.data() + 64, squish::kDxt5);
    const ImageEntryParsed label(texbin_lz77_compress(texture));
    Routes pending;
    unsigned matched = 0;
    for (auto code : {"ja", "en", "ko", "c1", "c2"}) {
        const auto file = fmt::format("tex_{}_custom_9.bin", code);
        const auto name = "product/d3/model/" + file;
        const auto path = fs::path("data") / name;
        if (!path_exists(path)) continue;
        std::istringstream input(read_file(path), std::ios::binary);
        auto atlas = Texbin::from_stream(input);
        require(atlas && atlas->rects.contains("CUS_IC0702"), "unexpected option atlas: " + file);
        ++matched;
        if (atlas->rects.contains("CUS_IC0703")) continue;
        const auto& sample = atlas->rects.at("CUS_IC0702");
        require(sample.w == 162 && sample.h == 26 && !atlas->images.contains("HAX_HYPER"),
            "unexpected RANDOM caption layout: " + file);
        atlas->images.emplace("HAX_HYPER", label);
        atlas->rects.emplace("CUS_IC0703", RectEntryParsed{"HAX_HYPER", 1, 1, 162, 26});
        std::ostringstream output(std::ios::binary);
        require(atlas->write(output), "could not cache HYPER caption");
        fs::create_directory("omnimix");
        check_path("omnimix", true);
        fs::create_directory("omnimix/_cache");
        check_path("omnimix/_cache", true);
        ScopeGuard restore([previous = legacy_cache] { legacy_cache = previous; });
        legacy_cache = true;
        pending.emplace(istring(name), snapshot(std::move(output).str(), file));
    }
    require(matched > 0, "missing FUZZ-UP custom_9 menu textures");
    option_routes.swap(pending);
}
#endif

void prepare_original_covers(const std::map<int, SongText>& originals, Routes& planned, bool native_text = false) {
    if (originals.empty())
        return;
    if (!native_text) {
        const game_font::PrivateFont font;
        const auto face = font.face();
        for (const auto& [id, text] : originals) {
            try {
                const auto title = original_art_path(id, "id");
                const auto artist = original_art_path(id, "at");
                planned.emplace(istring(title), snapshot(render_song_text(text.title, 64, face),
                    fs::path(title).filename().string()));
                planned.emplace(istring(artist), snapshot(render_song_text(text.artist, 48, face),
                    fs::path(artist).filename().string()));
            } catch (const std::exception& e) {
                log_warning("Customs original {} title or artist texture skipped: {}", id, e.what());
            }
        }
    }
    constexpr unsigned small_size = 64;
    constexpr unsigned large_size = 384;
    constexpr size_t jacket_header_size = 64;
    constexpr size_t jacket_size = jacket_header_size + large_size * large_size * 3;
    // M32-007 uploads the 384x384 RGB pixels directly, after the TXDT header.
    constexpr char jacket_header[] =
        "TXDT\x00\x01\x02\x00\x00\x01\x02\x00\x00\x06\xc0\x40"
        "\x01\x80\x01\x80\x11\x11\x10\x0e";
    std::map<istring, ImageEntryParsed> thumbnails;
    for (const auto& [id, text] : originals) {
        const auto& path = text.cover;
        try {
            if (!path_exists(path)) {
                log_warning("Customs original {} has no {}", id, path.filename().string());
                continue;
            }
            std::vector<uint8_t> pixels;
            unsigned width = large_size, height = large_size;
            const auto jacket_name = native_text ? fmt::format("product/jacket/img_jk{:02}.ifs/img_jk{:04}.tex", id / 100, id) : original_art_path(id);
            if (path.extension() == L".tex") {
                const auto jacket = read_file(path, jacket_size);
                require(jacket.size() == jacket_size &&
                        jacket.starts_with(std::string_view(jacket_header, sizeof(jacket_header) - 1)),
                    "expected a native 384x384 RGB TXDT cover: " + path.generic_string());
                // Use the original large texture for the game and its pixels for the thumbnail.
                pixels.resize(width * height * 4, 255);
                for (size_t i = 0; i < pixels.size() / 4; ++i)
                    std::memcpy(pixels.data() + i * 4, jacket.data() + jacket_header_size + i * 3, 3);
                planned.emplace(istring(jacket_name), istring(path.generic_string()));
            } else {
                const auto png = read_file(path);
                const auto* input = reinterpret_cast<const uint8_t*>(png.data());
                lodepng::State state;
                auto error = lodepng_inspect(&width, &height, &state, input, png.size());
                require(error == 0 && width > 0 && height > 0 && width <= 4096 && height <= 4096,
                    "invalid cover PNG or dimensions outside 1-4096");
                error = lodepng::decode(pixels, width, height, state, input, png.size());
                require(error == 0, lodepng_error_text(error));

                const auto large = resize_cover(pixels, width, height, large_size);
                std::string jacket(jacket_size, '\0');
                std::memcpy(jacket.data(), jacket_header, sizeof(jacket_header) - 1);
                jacket[47] = 1;
                for (size_t i = 0; i < large.size() / 4; ++i) {
                    for (size_t c = 0; c < 3; ++c)
                        jacket[jacket_header_size + i * 3 + c] =
                            static_cast<char>((large[i * 4 + c] * large[i * 4 + 3] + 127) / 255);
                }
                planned.emplace(istring(jacket_name), snapshot(jacket, fs::path(jacket_name).filename().string()));
            }
            const auto small = resize_cover(pixels, width, height, small_size);
            std::vector<uint8_t> texture(64 + small_size * small_size);
            constexpr char thumbnail_header[] =
                "TDXT\x00\x00\x01\x00\x00\x01\x01\x00\x40\x10\x00\x00"
                "\x40\x00\x40\x00\x1a\x10\x22\x11";
            std::memcpy(texture.data(), thumbnail_header, sizeof(thumbnail_header) - 1);
            texture[44] = 3;
            squish::CompressImage(small.data(), small_size, small_size, texture.data() + 64, squish::kDxt5);
            thumbnails.emplace(istring(fmt::format("IMG_JKB{:04}", id)),
                ImageEntryParsed(texbin_lz77_compress(texture)));
        } catch (const std::exception& e) {
            log_warning("Customs original {} cover skipped: {}", id, e.what());
        }
    }
    if (thumbnails.empty())
        return;
    constexpr auto folder = "product/d3/model";
    constexpr auto default_atlas = "tex_img_jkb00.bin";
    const auto update_atlas = [&](const std::string& filename, bool add_missing) {
        const istring key(fmt::format("{}/{}", folder, filename));
        try {
            const auto current = planned.find(key);
            const auto path = current == planned.end() ? fs::path("data") / key.c_str()
                                                       : fs::path(current->second.c_str());
            auto bytes = read_file(path);
            if (!add_missing && std::none_of(thumbnails.begin(), thumbnails.end(), [&](const auto& item) {
                    return bytes.find(item.first.c_str()) != std::string::npos;
                }))
                return;
            std::istringstream input(std::move(bytes), std::ios::binary);
            auto atlas = Texbin::from_stream(input);
            require(atlas.has_value(), "invalid stock cover atlas");
            std::vector<istring> applied;
            for (const auto& [name, image] : thumbnails) {
                if (!add_missing && !atlas->images.contains(name) && !atlas->rects.contains(name))
                    continue;
                atlas->images.insert_or_assign(name, image);
                atlas->rects.insert_or_assign(name, RectEntryParsed{name, 0, 0, small_size, small_size});
                applied.push_back(name);
            }
            if (applied.empty())
                return;
            std::ostringstream output(std::ios::binary);
            require(atlas->write(output), "could not write the original thumbnail archive");
            planned.insert_or_assign(key, snapshot(std::move(output).str(), filename));
            for (const auto& name : applied)
                thumbnails.erase(name);
        } catch (const std::exception& e) {
            log_warning("Customs thumbnails skipped for {}: {}", filename, e.what());
        }
    };
    std::error_code error;
    const auto source = fs::path("data") / folder;
    for (fs::directory_iterator files(source, error), end; files != end && !error && !thumbnails.empty();
         files.increment(error)) {
        const auto filename = files->path().filename().string();
        if (filename != default_atlas && filename.starts_with("tex_img_jkb") && filename.ends_with(".bin"))
            update_atlas(filename, false);
    }
    if (!thumbnails.empty())
        update_atlas(default_atlas, true);
}

std::string_view name(const Node& node) {
    return {node.name(), node.name_size()};
}

std::string_view value(const Node& node) {
    return {node.value(), node.value_size()};
}

Node& field(Node& parent, const char* key) {
    auto* child = parent.first_node(key);
    require(child && !child->next_sibling(key), fmt::format("expected one {} in {}", key, name(parent)));
    return *child;
}

std::string_view attribute(const Node& node, const char* key) {
    const auto* attr = node.first_attribute(key);
    if (!attr)
        return {};
    require(!attr->next_attribute(key), fmt::format("duplicate {} in {}", key, name(node)));
    return {attr->value(), attr->value_size()};
}

bool space(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

std::optional<int> integer(std::string_view s) {
    int number = 0;
    const auto [ptr, error] = std::from_chars(s.data(), s.data() + s.size(), number);
    if (error != std::errc{} || ptr != s.data() + s.size())
        return std::nullopt;
    return number;
}

std::vector<int64_t> numbers(const Node& node) {
    std::vector<int64_t> result;
    auto s = value(node);
    while (!s.empty()) {
        if (space(s.front())) {
            s.remove_prefix(1);
            continue;
        }
        int64_t n = 0;
        const auto [ptr, error] = std::from_chars(s.data(), s.data() + s.size(), n);
        require(error == std::errc{} && (ptr == s.data() + s.size() || space(*ptr)),
            fmt::format("invalid number in {}", name(node)));
        result.push_back(n);
        s.remove_prefix(ptr - s.data());
    }
    return result;
}

int scalar(Node& node, const char* key) {
    const auto values = numbers(field(node, key));
    require(values.size() == 1 && values[0] >= INT32_MIN && values[0] <= INT32_MAX,
        fmt::format("invalid {}", key));
    return static_cast<int>(values[0]);
}

struct Xml {
    std::string bytes;
    Document document;
    Node* root = nullptr;

    Xml(const fs::path& path, const char* root_name) : bytes(read_file(path)) {
        require(bytes.find('\0') == std::string::npos && bytes.find("<!DOCTYPE") == std::string::npos,
            "expected text XML: " + path.generic_string());
        require(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
                    static_cast<int>(bytes.size()), nullptr, 0) > 0,
            "expected UTF-8: " + path.generic_string());
        try {
            document.parse<rapidxml::parse_no_data_nodes | rapidxml::parse_declaration_node |
                           rapidxml::parse_validate_closing_tags>(&bytes[0]);
        } catch (const rapidxml::parse_error& e) {
            throw std::runtime_error(path.generic_string() + ": " + e.what());
        }
        for (auto* node = document.first_node(); node; node = node->next_sibling()) {
            if (node->type() != rapidxml::node_element)
                continue;
            require(!root && name(*node) == root_name, "expected one " + std::string(root_name) +
                    " in " + path.generic_string());
            root = node;
        }
        require(root != nullptr, "missing XML root: " + path.generic_string());
    }

    std::string serialize() const {
        std::string output;
        rapidxml::print(std::back_inserter(output), document, rapidxml::print_no_indenting);
        return output;
    }
};

void validate_leaf(const Node& node) {
    require(!node.first_node(), fmt::format("unexpected child in {}", name(node)));
    const auto type = attribute(node, "__type");
    if (type == "str")
        return;
    const auto array_count = attribute(node, "__count");
    const auto count = array_count.empty() ? std::optional<int>(1) : integer(array_count);
    const auto values = numbers(node);
    require(count && *count >= 0 && values.size() == static_cast<size_t>(*count),
        fmt::format("wrong number of values in {}", name(node)));
    static const std::map<std::string_view, std::pair<int64_t, int64_t>> ranges = {
        {"bool", {0, 1}}, {"s8", {INT8_MIN, INT8_MAX}}, {"u8", {0, UINT8_MAX}},
        {"s16", {INT16_MIN, INT16_MAX}}, {"u16", {0, UINT16_MAX}},
        {"s32", {INT32_MIN, INT32_MAX}}, {"u32", {0, UINT32_MAX}},
    };
    const auto range = ranges.find(type);
    require(range != ranges.end(), fmt::format("unknown type in {}", name(node)));
    for (auto n : values) {
        require(n >= range->second.first && n <= range->second.second,
            fmt::format("out-of-range value in {}", name(node)));
    }
}

void validate_mdb(Node& custom, Node& schema, int id, PackKind kind) {
    size_t fields = 0;
    for (auto* node = schema.first_node(); node; node = node->next_sibling()) {
        auto& other = field(custom, node->name());
        require(attribute(other, "__type") == attribute(*node, "__type") &&
                    attribute(other, "__count") == attribute(*node, "__count"),
            fmt::format("MDB type or count differs for {}", name(other)));
        validate_leaf(other);
        ++fields;
    }
    for (auto* node = custom.first_node(); node; node = node->next_sibling()) {
        require(fields > 0, "unexpected MDB field");
        --fields;
    }
    const int sequence = scalar(custom, "seq_id");
    require(scalar(custom, "music_id") == id &&
            (sequence == id || (kind == PackKind::edit && sequence == scalar(schema, "seq_id"))),
        "MDB music_id and seq_id must match the directory");
    if (kind == PackKind::replacement || kind == PackKind::edit)
        require(scalar(custom, "xg_seq_flag") == scalar(schema, "xg_seq_flag"),
            "xg_seq_flag must match the original SQ3 layout");
}

struct ChartStats {
    bool present = false;
    int total = 0;
    std::array<int, 9> lanes{};
    bool operator==(const ChartStats&) const = default;
};
using Levels = std::array<ChartStats, level_count>;
using Stats = std::array<Levels, part_count>;

bool has_master(const Stats& stats) {
    return std::ranges::any_of(stats, [](const Levels& levels) { return levels[master_level].present; });
}

struct DrumSamples {
    std::array<std::map<uint32_t, unsigned>, 9> counts;
    std::map<uint32_t, std::vector<size_t>> references;
};

uint32_t u32(std::string_view bytes, size_t offset) {
    const auto* b = reinterpret_cast<const uint8_t*>(bytes.data() + offset);
    return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
}

void validate_sq3(std::string_view bytes, int id, bool drums, Stats& stats,
    DrumSamples* drum_samples = nullptr) {
    require(bytes.size() >= 32 && bytes.starts_with("SEQP") && bytes[6] != 2 &&
            u32(bytes, 20) == static_cast<uint32_t>(id), "invalid SQ3 header or song ID");
    size_t pos = u32(bytes, 16);
    const auto blocks = u32(bytes, 24);
    require(pos >= 32 && pos <= bytes.size() && blocks > 0 && blocks <= (bytes.size() - pos) / 48,
        "invalid SQ3 directory");
    bool chart_found = false;
    for (uint32_t block = 0; block < blocks; ++block) {
        require(bytes.size() - pos >= 48, "truncated SQ3 block");
        const size_t len = u32(bytes, pos);
        size_t offset = u32(bytes, pos + 4);
        if (offset == 0)
            offset = 16;
        require(len <= bytes.size() - pos && offset >= 16 && offset <= len && len - offset >= 32 &&
                bytes.substr(pos + offset, 4) == "SQ3T", "invalid SQ3 block header");
        const size_t header = pos + offset;
        const size_t header_len = u32(bytes, header + 12);
        const size_t events = u32(bytes, header + 16);
        const auto kind = uint8_t(bytes[header + 21]);
        const auto level = uint8_t(bytes[header + 22]);
        const auto part = uint8_t(bytes[header + 23]);
        const size_t stride = u32(bytes, header + 28);
        require(header_len >= 32 && header_len <= len - offset && stride >= 56 &&
                events <= (len - offset - header_len) / stride, "invalid SQ3 event table");
        pos += len;
        if (kind != 0 || part >= part_count || level >= level_count)
            continue;
        require((part == 0) == drums, "SQ3 contains a chart for the wrong instrument");
        require(bytes[header + 24] || bytes[header + 25], "SQ3 has a zero tick rate");
        require(bytes[header + 26] || bytes[header + 27], "SQ3 has a zero beat division");
        auto& chart = stats[part][level];
        require(!chart.present, "duplicate SQ3 instrument and difficulty");
        chart_found = chart.present = true;
        for (size_t i = 0; i < events; ++i) {
            const size_t event = header + header_len + i * stride;
            if (bytes[event + 4] != 16)
                continue;
            const auto sample = u32(bytes, event + 32);
            if (drum_samples && sample > 0 && sample < 16)
                drum_samples->references[sample].push_back(event + 32);
            if (bytes[event + 52] != 0)
                continue;
            const auto lane = uint8_t(bytes[event + 48]);
            ++chart.total;
            if (drums) {
                require(lane < chart.lanes.size(), "invalid SQ3 drum lane");
                ++chart.lanes[lane];
                if (drum_samples)
                    ++drum_samples->counts[lane][sample];
            } else {
                require(lane <= 31, "invalid SQ3 fret mask");
                if (lane == 0)
                    ++chart.lanes[5];
                for (size_t fret = 0; fret < 5; ++fret)
                    chart.lanes[fret] += (lane >> fret) & 1;
            }
        }
    }
    require(chart_found, "SQ3 contains no chart");
}

std::optional<std::string> append_missing_masters(std::string_view original, std::string_view custom,
    int id, bool drums) {
    Stats original_stats{};
    validate_sq3(original, id, drums, original_stats);
    if (has_master(original_stats))
        return std::nullopt;
    std::array<std::string_view, part_count> masters{};
    const auto blocks = [](std::string_view sq3, auto accept) {
        size_t pos = u32(sq3, 16);
        for (uint32_t i = 0; i < u32(sq3, 24); ++i) {
            const size_t length = u32(sq3, pos);
            const size_t offset = u32(sq3, pos + 4);
            const size_t header = pos + (offset ? offset : 16);
            accept(sq3.substr(pos, length), uint8_t(sq3[header + 21]),
                uint8_t(sq3[header + 22]), uint8_t(sq3[header + 23]));
            pos += length;
        }
        return pos;
    };
    blocks(custom, [&](std::string_view block, unsigned kind, unsigned level, unsigned part) {
        if (kind == 0 && level == master_level && part < masters.size())
            masters[part] = block;
    });
    if (std::ranges::all_of(masters, &std::string_view::empty))
        return std::nullopt;

    std::string merged(original.substr(0, u32(original, 16)));
    uint32_t count = u32(original, 24);
    const auto end = blocks(original, [&](std::string_view block, unsigned, unsigned, unsigned) {
        merged.append(block);
    });
    for (const auto block : masters) {
        if (!block.empty()) {
            merged.append(block);
            ++count;
        }
    }
    merged.append(original.substr(end));
    const uint32_t length = u32(original, 12) + static_cast<uint32_t>(merged.size()) -
        static_cast<uint32_t>(original.size());
    std::memcpy(merged.data() + 12, &length, sizeof(length));
    std::memcpy(merged.data() + 24, &count, sizeof(count));
    return merged;
}

Levels read_notes(Node& root, size_t part) {
    auto& group = part == 0 ? field(root, "dm")
                           : field(field(root, "gf"), part == 1 ? "seq_type0" : "seq_type1");
    Levels levels{};
    for (size_t level = 0; level < level_count; ++level) {
        auto& record = field(group, fmt::format("diff_level{}", level).c_str());
        auto& pad = field(record, part == 0 ? "pad" : "fret");
        auto& note_count = field(record, "notes_nr");
        const size_t lane_count = part == 0 ? 9 : 6;
        require(attribute(note_count, "__type") == "s32" && attribute(note_count, "__count").empty() &&
                attribute(pad, "__type") == "s32" &&
                attribute(pad, "__count") == std::to_string(lane_count), "invalid Notes types or lane count");
        validate_leaf(note_count);
        validate_leaf(pad);
        auto& chart = levels[level];
        chart.total = scalar(record, "notes_nr");
        require(chart.total >= 0, "negative Notes count");
        const auto lanes = numbers(pad);
        for (size_t i = 0; i < lanes.size(); ++i) {
            require(lanes[i] >= 0 && lanes[i] <= chart.total, "invalid Notes lane count");
            chart.lanes[i] = static_cast<int>(lanes[i]);
        }
    }
    return levels;
}

Node& notes_group(Node& root, size_t part) {
    return part == 0 ? field(root, "dm") : field(field(root, "gf"), part == 1 ? "seq_type0" : "seq_type1");
}

bool normalize_legacy_drum_notes(Xml& notes, size_t level, const ChartStats& supplied,
    const ChartStats& measured) {
    if (supplied.total != measured.total)
        return false;
    // Early packages wrote pad counts in screen order instead of SQ3 lane order.
    constexpr std::array legacy_slots{1, 3, 5, 4, 6, 8, 0, 7, 2};
    for (size_t lane = 0; lane < legacy_slots.size(); ++lane) {
        if (supplied.lanes[legacy_slots[lane]] != measured.lanes[lane])
            return false;
    }

    auto& row = field(field(*notes.root, "dm"), fmt::format("diff_level{}", level).c_str());
    const auto counts = fmt::format("{}", fmt::join(measured.lanes, " "));
    field(row, "pad").value(notes.document.allocate_string(counts.c_str()));
    return true;
}

using RowIndex = std::map<int, Node*>;

RowIndex index_rows(Node& parent, const char* tag) {
    RowIndex index;
    for (auto* row = parent.first_node(tag); row; row = row->next_sibling(tag)) {
        const auto id = scalar(*row, "music_id");
        require(index.emplace(id, row).second, fmt::format("duplicate {} for {}", tag, id));
    }
    return index;
}

Node* copy_row(Document& document, const Node& source) {
    const auto copy = [&](const char* str, size_t size) {
        return size ? document.allocate_string(str, size + 1) : nullptr;
    };
    auto* node = document.allocate_node(source.type(), copy(source.name(), source.name_size()),
        copy(source.value(), source.value_size()), source.name_size(), source.value_size());
    for (auto* a = source.first_attribute(); a; a = a->next_attribute()) {
        node->append_attribute(document.allocate_attribute(copy(a->name(), a->name_size()),
            copy(a->value(), a->value_size()), a->name_size(), a->value_size()));
    }
    for (auto* child = source.first_node(); child; child = child->next_sibling())
        node->append_node(copy_row(document, *child));
    return node;
}

void replace_row(Xml& xml, Node* original, Node* replacement) {
    if (original) {
        xml.root->insert_node(original, replacement);
        xml.root->remove_node(original);
    } else {
        xml.root->append_node(replacement);
    }
}

void set_number(Document& doc, Node& node, int number) {
    const auto str = std::to_string(number);
    node.value(doc.allocate_string(str.c_str()));
}

void validate_phrase(Node& row, int id) {
    const auto read = [&](const char* key) {
        auto& leaf = field(row, key);
        require(attribute(leaf, "__type") == "s32" && attribute(leaf, "__count").empty() &&
                !leaf.first_node(), "invalid Phrase field: " + std::string(key));
        return scalar(row, key);
    };
    require(read("music_id") == id, "Phrase music_id must match the directory");
    require(read("version") >= 0, "invalid Phrase version");
    const auto count = read("num");
    require(count >= 1 && count <= 16, "invalid Phrase address count");
    int previous = -1;
    for (int i = 1; i <= 16; ++i) {
        const auto address = read(fmt::format("address{}", i).c_str());
        const auto type = read(fmt::format("type{}", i).c_str());
        require(address >= 0 && type >= 0, "negative Phrase address or type");
        if (i <= count) {
            require(address > previous, "Phrase addresses must be strictly increasing");
            previous = address;
        }
    }
}

using IfsMembers = std::map<std::string, std::string_view>;

// Stock -p0 archives may reference members of the primary SEQ by name.
// Standalone packs still require local members and reject external references.
IfsMembers ifs_members(std::string_view bytes, const IfsMembers* parent = nullptr,
    std::string_view parent_name = {}) {
    require(bytes.size() >= 36 && bytes.starts_with("\x6c\xad\x8f\x89"), "invalid IFS signature");
    const auto be32 = [](std::string_view data, size_t at) {
        require(at <= data.size() && data.size() - at >= 4, "truncated IFS manifest");
        return std::byteswap(u32(data, at));
    };
    const auto flags = static_cast<uint8_t>(bytes[5]);
    const size_t manifest_start = (flags & 2) ? 36 : 20;
    const size_t payload_start = be32(bytes, 16);
    require(bytes[4] == 0 && static_cast<uint8_t>(bytes[6]) == 0xff &&
            (flags ^ static_cast<uint8_t>(bytes[7])) == 0xff &&
            payload_start >= manifest_start + 12 && payload_start <= bytes.size(),
        "invalid IFS manifest header");
    const auto manifest = bytes.substr(manifest_start, payload_start - manifest_start);
    const auto mode = static_cast<uint8_t>(manifest[1]);
    require(static_cast<uint8_t>(manifest[0]) == 0xa0 && (mode == 0x42 || mode == 0x45) &&
            (static_cast<uint8_t>(manifest[2]) ^ static_cast<uint8_t>(manifest[3])) == 0xff,
        "expected a binary XML IFS manifest");
    const size_t nodes_length = be32(manifest, 4);
    require(nodes_length <= manifest.size() - 12, "invalid IFS node section size");
    const auto nodes = manifest.substr(8, nodes_length);
    const auto values_length = be32(manifest, 8 + nodes_length);
    require(values_length <= manifest.size() - 12 - nodes_length, "invalid IFS value section size");
    const auto values = manifest.substr(12 + nodes_length, values_length);
    size_t at = 0;
    size_t value_at = 0;
    size_t byte_at = 0;
    int depth = 0;
    bool root_seen = false;
    bool metadata = false;
    bool parent_seen = false;
    struct Member {
        std::string name;
        size_t offset;
        size_t size;
        bool inherited = false;
    };
    std::optional<Member> pending;
    IfsMembers members;
    while (at < nodes.size()) {
        const auto type = static_cast<uint8_t>(nodes[at++]);
        if (type == 0xfe) {
            require(depth > 0, "invalid IFS closing node");
            --depth;
            if (depth == 1) {
                metadata = false;
                if (pending) {
                    const auto& [name, offset, size, inherited] = *pending;
                    std::string_view data;
                    if (inherited) {
                        const auto found = parent->find(name);
                        require(found != parent->end() && found->second.size() == size,
                            "invalid inherited IFS member: " + name);
                        data = found->second;
                    } else {
                        require(size > 0 && offset <= bytes.size() - payload_start &&
                                size <= bytes.size() - payload_start - offset, "IFS member is out of bounds");
                        data = bytes.substr(payload_start + offset, size);
                    }
                    require(members.emplace(name, data).second, "duplicate IFS member: " + name);
                    pending.reset();
                }
            }
            continue;
        }
        if (type == 0xff) {
            require(root_seen && depth == 0 && value_at == values.size(), "incomplete IFS manifest");
            return members;
        }
        require(at < nodes.size(), "missing IFS node name");
        const auto descriptor = static_cast<uint8_t>(nodes[at++]);
        const size_t length = mode == 0x42 ? descriptor : (descriptor & 0xbf) + 1;
        const size_t packed = mode == 0x42 ? (length * 6 + 7) / 8 : length;
        require(length > 0 && packed <= nodes.size() - at, "invalid IFS node name");
        std::string encoded;
        if (mode == 0x42) {
            constexpr std::string_view alphabet = "0123456789:ABCDEFGHIJKLMNOPQRSTUVWXYZ_abcdefghijklmnopqrstuvwxyz";
            for (size_t i = 0; i < length; ++i) {
                const size_t bit = i * 6;
                unsigned pair = static_cast<uint8_t>(nodes[at + bit / 8]) << 8;
                if (bit / 8 + 1 < packed)
                    pair |= static_cast<uint8_t>(nodes[at + bit / 8 + 1]);
                encoded += alphabet[(pair >> (10 - bit % 8)) & 63];
            }
        } else {
            encoded = nodes.substr(at, length);
        }
        at += packed;
        if (depth == 0) {
            require(!root_seen && type == 1 && encoded == "imgfs", "invalid IFS root");
            root_seen = true;
        } else if (depth == 1 && type == ((flags & 1) ? 30 : 20)) {
            const size_t offset = be32(values, value_at);
            const size_t size = be32(values, value_at + 4);
            value_at += 8;
            if (flags & 1) {
                be32(values, value_at);
                value_at += 4;
            }
            const auto extension = encoded.rfind("_E");
            require(extension != std::string::npos, "invalid IFS member name: " + encoded);
            std::string member;
            for (size_t i = 0; i < extension; ++i) {
                member += encoded[i];
                if (encoded[i] == '_' && i + 1 < extension && encoded[i + 1] == '_')
                    ++i;
            }
            member += "." + encoded.substr(extension + 2);
            pending = Member{std::move(member), offset, size};
        } else if (depth == 1 && type == 1 && encoded == "_info_") {
            metadata = true;
        } else if (depth == 1 && type == 11 && encoded == "_super_" && parent && !parent_seen) {
            const size_t size = be32(values, value_at);
            value_at += 4;
            require(size == parent_name.size() + 1 && size <= values.size() - value_at &&
                    values.substr(value_at, size - 1) == parent_name && values[value_at + size - 1] == '\0',
                "unexpected parent IFS archive");
            value_at += (size + 3) & ~size_t(3);
            metadata = parent_seen = true;
        } else if (depth == 2 && type == 3 && encoded == "i" && pending && parent_seen) {
            // Binary XML packs consecutive u8 values into the same aligned word.
            if (byte_at % 4 == 0)
                byte_at = value_at;
            require(!pending->inherited && byte_at < values.size() && values[byte_at] == 1,
                "invalid parent IFS index");
            ++byte_at;
            value_at = std::max(value_at, (byte_at + 3) & ~size_t(3));
            pending->inherited = true;
        } else {
            require(metadata && depth == 2 &&
                    ((type == 10 && encoded == "md5") || (type == 7 && encoded == "size")),
                "unexpected node in flat IFS manifest: " + encoded);
            const size_t size = be32(values, value_at);
            value_at += 4;
            if (type == 10) {
                require(size == 16 && size <= values.size() - value_at, "invalid IFS payload digest");
                value_at += size;
            }
        }
        ++depth;
    }
    throw std::runtime_error("missing end of IFS manifest");
}

bool stock_has_master(const std::string& base, int id, const std::array<std::string, 2>& chart_names,
    const std::vector<int64_t>& contains) {
    const auto check = [&](const IfsMembers& members) {
        for (size_t i = 0; i < chart_names.size(); ++i) {
            if (!contains.at(1 - i))
                continue;
            const auto file = members.find(chart_names[i]);
            require(file != members.end(), "original SEQ is missing " + chart_names[i]);
            Stats stats{};
            validate_sq3(file->second, id, i == 0, stats);
            if (has_master(stats))
                return true;
        }
        return false;
    };
    const auto main = fs::path("data") / (base + "_seq.ifs");
    const auto original = read_file(main, max_original_archive_size);
    const auto members = ifs_members(original);
    if (check(members))
        return true;
    const auto split = fs::path("data") / (base + "_seq-p0.ifs");
    if (path_exists(split)) {
        const auto split_bytes = read_file(split, max_original_archive_size);
        return check(ifs_members(split_bytes, &members, main.filename().string()));
    }
    return false;
}

void validate_standalone_archive(const IfsMembers& members,
    const std::string& number, const std::string& kind, const std::array<std::string, 2>& charts,
    bool stock_audio = false) {
    const auto has = [&](const std::string& name, std::string_view magic) {
        const auto found = members.find(name);
        require(found != members.end() && found->second.size() > 32 && found->second.starts_with(magic),
            "missing or invalid IFS member " + name);
    };
    for (size_t i = 0; i < charts.size(); ++i) {
        if (charts[i].empty())
            continue;
        const char instrument = i == 0 ? 'd' : 'g';
        if (kind == "seq") {
            const auto file = instrument + number + ".sq3";
            const auto found = members.find(file);
            require(found != members.end() && found->second == charts[i],
                "packed SQ3 differs from loose SQ3: " + file);
            has("spu" + number + instrument + ".va3", "VA3W");
        } else {
            constexpr std::string_view bmp("BMP\0", 4);
            has("i" + number + (i == 0 ? "dm.bin" : "gf.bin"), bmp);
            const auto prefix = "bgm" + number;
            if (i == 0) {
                if (!stock_audio)
                    has(prefix + "d__k.bin", bmp);
                has(prefix + "d_bk.bin", bmp);
            } else {
                if (!stock_audio)
                    has(prefix + "___k.bin", bmp);
                has(prefix + "__bk.bin", bmp);
                has(prefix + "_gbk.bin", bmp);
            }
        }
    }
}

void add_member(Routes& pack, const std::string& base, const std::string& archive,
    const std::string& member, const istring& target);

std::string normalize_drum_bank(std::string bank, const DrumSamples& samples, std::string& chart) {
    require(bank.size() >= 84, "truncated drum sound bank");
    const size_t table = u32(bank, 20);
    const size_t data = u32(bank, 24);
    const size_t count = u32(bank, 8);
    constexpr size_t record_size = 64;
    require(table >= 84 && data >= table && data <= bank.size() &&
            count <= (data - table) / record_size, "invalid drum sound bank directory");
    std::set<unsigned> ids;
    std::array<bool, 256> occupied{};
    for (size_t i = 0; i < count; ++i) {
        const auto id = u32(bank, table + i * record_size + 24) >> 16;
        ids.insert(id);
        occupied[id & 0xff] = true;
    }
    const auto header = std::string_view(bank).substr(64, 4);
    require(header == "GDXG" || header == "GDXH", "unsupported drum sound bank header");
    const size_t pad_defaults = header == "GDXG" ? 9 : 6;
    require(table >= 68 + pad_defaults * sizeof(uint16_t), "truncated drum sound bank defaults");
    const auto fill_defaults = header == "GDXH" && table == 84 &&
        std::string_view(bank).substr(68, 12).find_first_not_of('\0') == std::string_view::npos;

    // M32's per-hit DM player sends IDs below 16 to its dedicated audio tracks.
    // Move only keysounds used for judged notes. Leave backing-track IDs alone.
    std::map<uint32_t, uint16_t> remapped;
    for (const auto& lane : samples.counts) {
        for (const auto& [id, _] : lane) {
            if (id == 0 || id >= 16 || !ids.contains(id) || remapped.contains(id))
                continue;
            unsigned regular = 16;
            while (regular < occupied.size() && occupied[regular])
                ++regular;
            require(regular < occupied.size(), "no free DM keysound ID outside dedicated tracks");
            occupied[regular] = true;
            remapped.emplace(id, static_cast<uint16_t>(regular));
        }
    }
    for (const auto& [old_id, new_id] : remapped) {
        for (const size_t offset : samples.references.at(old_id)) {
            const uint32_t value = new_id;
            std::memcpy(chart.data() + offset, &value, sizeof(value));
        }
    }
    const auto update_id = [&](size_t offset) {
        uint16_t old;
        std::memcpy(&old, bank.data() + offset, sizeof(old));
        if (const auto updated = remapped.find(old); updated != remapped.end())
            std::memcpy(bank.data() + offset, &updated->second, sizeof(old));
    };
    for (size_t i = 0; i < count; ++i)
        update_id(table + i * record_size + 26);
    for (size_t i = 0; i < pad_defaults; ++i)
        update_id(68 + i * sizeof(uint16_t));
    if (!remapped.empty())
        log_info("Customs moved {} judged DM keysounds out of dedicated audio track slots", remapped.size());
    if (!fill_defaults)
        return bank;

    // The original DM reader uses nine defaults in GDXG, in SQ3 lane order.
    // Keep each sample ID and offset relative to the PCM payload intact.
    std::array<uint16_t, 9> defaults{};
    for (size_t lane = 0; lane < samples.counts.size(); ++lane) {
        unsigned best = 0;
        for (const auto& [id, uses] : samples.counts[lane]) {
            if (id != 0 && ids.contains(id) && uses > best) {
                const auto updated = remapped.find(id);
                defaults[lane] = updated == remapped.end() ? static_cast<uint16_t>(id) : updated->second;
                best = uses;
            }
        }
    }
    if (std::none_of(defaults.begin(), defaults.end(), [](auto sample) { return sample != 0; }))
        return bank;

    std::string result(bank.substr(0, table));
    result.resize(88);
    result.append(bank, table, data - table);
    result.resize((result.size() + 15) & ~size_t(15));
    const auto write = [&](size_t offset, uint32_t value) {
        std::memcpy(result.data() + offset, &value, sizeof(value));
    };
    write(12, 24);
    write(20, 88);
    write(24, static_cast<uint32_t>(result.size()));
    result.replace(64, 4, "GDXG");
    std::memcpy(result.data() + 68, defaults.data(), sizeof(defaults));
    result.append(bank, data);
    log_info("Customs drum bank defaults: {}", fmt::join(defaults, ", "));
    return result;
}

void add_original_archive(Routes& pack, const fs::path& directory, const std::string& base,
    const std::string& number, const std::string& kind, const std::array<std::string, 2>& charts,
    const DrumSamples& drum_samples, std::string* drum_chart = nullptr) {
    const auto name = "m" + number + "_" + kind + ".ifs";
    const auto bytes = read_file(directory / name, max_original_archive_size);
    require(bytes.size() >= 36 && bytes.compare(0, 4, "\x6c\xad\x8f\x89", 4) == 0,
        "invalid song archive: " + name);
    try {
        const auto members = ifs_members(bytes);
        validate_standalone_archive(members, number, kind, charts);
        if (drum_chart && !charts[0].empty()) {
            const auto filename = "spu" + number + "d.va3";
            const auto original = members.at(filename);
            *drum_chart = charts[0];
            const auto bank = normalize_drum_bank(std::string(original), drum_samples, *drum_chart);
            add_member(pack, base, "seq", filename, snapshot(bank, filename));
        }
    } catch (const std::exception& e) {
        throw std::runtime_error(name + ": " + e.what());
    }
    const auto target = snapshot(bytes, name);
    pack.emplace(istring(fmt::format("{}_{}.ifs", base, kind)), target);
    pack.emplace(istring(fmt::format("{}_{}-p0.ifs", base, kind)), target);
}

void add_member(Routes& pack, const std::string& base, const std::string& archive,
    const std::string& member, const istring& target) {
    pack.emplace(istring(fmt::format("{}_{}.ifs/{}", base, archive, member)), target);
    pack.emplace(istring(fmt::format("{}_{}-p0.ifs/{}", base, archive, member)), target);
}

void borrow_edit_music(Routes& pack, Routes& member_names, const std::string& base,
    const std::string& number, int original_sequence) {
    require(original_sequence >= 0, "EDIT base song has an invalid sequence ID");
    const auto stock_number = fmt::format("{:04}", original_sequence);
    const auto stock = fmt::format("./data/ifs_pack/d{:03}/m{}", original_sequence / 10, stock_number);
    for (const auto* kind : {"seq", "bgm"}) {
        const auto main = fmt::format("{}_{}.ifs", stock, kind);
        const auto split = fmt::format("{}_{}-p0.ifs", stock, kind);
        check_path(main, false);
        const bool has_split = path_exists(split);
        if (has_split)
            check_path(split, false);
        pack.emplace(istring(fmt::format("{}_{}.ifs", base, kind)), istring(main));
        pack.emplace(istring(fmt::format("{}_{}-p0.ifs", base, kind)), istring(has_split ? split : main));
    }

    // ImageFS mounts the stock archive under the EDIT name. Keep that mount
    // and look up member names using the original sequence ID.
    const auto borrow = [&](const char* kind, std::string_view pattern) {
        const auto format = fmt::runtime(pattern);
        add_member(member_names, base, kind, fmt::format(format, number),
            istring(fmt::format(format, stock_number)));
    };
    for (const auto pattern : {"spu{}d.va3", "spu{}g.va3", "event{}.ev2", "event{}.evt", "d{}.sq2", "g{}.sq2"})
        borrow("seq", pattern);
    for (const auto pattern : {"i{}dm.bin", "i{}gf.bin", "bgm{}___k.bin", "bgm{}__bk.bin", "bgm{}_gbk.bin",
                                "bgm{}d__k.bin", "bgm{}d_bk.bin"})
        borrow("bgm", pattern);
}

std::string make_edit_title(std::string_view title) {
    constexpr std::string_view edit_suffix = " ［EDIT］";
    constexpr size_t native_title_capacity = 96;
    constexpr std::array markers{std::string_view("[EDIT]"), std::string_view("［EDIT］")};
    for (const auto marker : markers) {
        if (title.ends_with(marker)) {
            title.remove_suffix(marker.size());
            break;
        }
    }
    while (!title.empty() && space(title.back()))
        title.remove_suffix(1);

    // The UI applies its own [c:...] and [sz:...] tags around this title.
    auto size = std::min(title.size(), native_title_capacity - 1 - edit_suffix.size());
    while (size < title.size() && (static_cast<unsigned char>(title[size]) & 0xc0) == 0x80)
        --size;
    std::string result(title.substr(0, size));
    result.append(edit_suffix);
    return result;
}

void add_standalone_movie(Routes& pack, const fs::path& directory, const std::string& number,
    Node& mdb_row) {
    const auto name = "mv" + number + ".wmv";
    const auto path = directory / name;
    const bool unique = scalar(mdb_row, "xg_movie_disp_type") == 0;
    require(path_exists(path) == unique, unique ? "song-specific movie is missing: " + name
                                               : name + " requires xg_movie_disp_type=0");
    if (!unique)
        return;
    check_path(path, false);
    std::ifstream video(path, std::ios::binary);
    constexpr std::array<unsigned char, 16> asf{
        0x30, 0x26, 0xb2, 0x75, 0x8e, 0x66, 0xcf, 0x11,
        0xa6, 0xd9, 0x00, 0xaa, 0x00, 0x62, 0xce, 0x6c};
    std::array<unsigned char, asf.size()> header{};
    require(video.read(reinterpret_cast<char*>(header.data()), header.size()) && header == asf,
        "song-specific movie must use a native ASF/WMV container");
    pack.emplace(istring("product/movie/music/" + name), istring(path.generic_string()));
}

std::optional<SongText> load_pack(const fs::path& directory, int id, Node& original_mdb, Node* original_notes,
    Xml& mdb, Xml& notes, Routes& planned, Routes& planned_member_names, MasterOverrides& planned_masters,
    PackKind kind = PackKind::replacement, bool legacy = false) {
    check_path(directory, true);
    const auto number = fmt::format("{:04}", id);
    const auto base = fmt::format("ifs_pack/d{:03}/m{}", id / 10, number);
    const bool independent = kind != PackKind::replacement;
    const bool standalone = kind == PackKind::original;
    const bool omnimix = kind == PackKind::omnimix;
    const std::array chart_names{"d" + number + ".sq3", "g" + number + ".sq3"};
    const auto old_ratings = numbers(field(original_mdb, "xg_diff_list"));
    constexpr std::array rating_offsets{5, 0, 10};
    if (!independent) {
        require(original_notes, "MASTER EDIT requires the original Notes row");
        for (size_t part = 0; part < part_count; ++part) {
            if (old_ratings.at(rating_offsets[part] + master_level) > 0 ||
                read_notes(*original_notes, part)[master_level].total > 0)
                return std::nullopt;
        }
        if (stock_has_master(base, id, chart_names, numbers(field(original_mdb, "contain_stat"))))
            return std::nullopt;
    }
    auto author_mdb = Xml(directory / "mdb.xml", "mdb_data");
    auto author_notes = Xml(directory / "notes_info.xml", "seq_info");
    if (legacy && !author_mdb.root->first_node("classics_diff_list")) {
        // Format 205 omits the classic-only fields carried by the format 203 row.
        auto* converted = copy_row(author_mdb.document, original_mdb);
        const bool has_stock = scalar(original_mdb, "music_id") == id;
        for (auto* to = converted->first_node(); to; to = to->next_sibling()) {
            auto* from = author_mdb.root->first_node(to->name());
            if (!from) {
                const auto k = name(*to);
                require(k == "classics_diff_list" || k == "first_classic_ver" || k == "b_session" ||
                        k == "pad_diff" || k == "secret" || k == "chart_list", "incomplete Omnimix MDB");
                if (!has_stock) {
                    std::vector<int> zeros(numbers(*to).size());
                    const auto v = fmt::format("{}", fmt::join(zeros, " "));
                    to->value(author_mdb.document.allocate_string(v.c_str()));
                }
                continue;
            }
            require(!from->next_sibling(to->name()) && attribute(*from,"__type") == attribute(*to,"__type"),
                    "invalid Omnimix MDB field");
            validate_leaf(*from);
            if (name(*to) == "disable_area" && attribute(*from,"__count") == "4") {
                auto areas = numbers(*from);
                areas.resize(3);
                const auto v = fmt::format("{}", fmt::join(areas, " "));
                to->value(author_mdb.document.allocate_string(v.c_str()));
            } else {
                require(attribute(*from,"__count") == attribute(*to,"__count"), "invalid Omnimix MDB array size");
                to->value(from->value(), from->value_size());
            }
        }
        author_mdb.root = converted;
    }
    validate_mdb(*author_mdb.root, original_mdb, id, kind);
    if (kind == PackKind::edit) {
        set_number(author_mdb.document, field(*author_mdb.root, "seq_id"), id);
        for (const auto key : {"xg_movie_disp_type", "xg_movie_disp_id"})
            set_number(author_mdb.document, field(*author_mdb.root, key), scalar(original_mdb, key));
    }
    if (scalar(*author_mdb.root, "bpm2") == scalar(*author_mdb.root, "bpm"))
        set_number(author_mdb.document, field(*author_mdb.root, "bpm2"), 0);
    require(scalar(*author_notes.root, "music_id") == id, "Notes music_id must match the directory");
    SongText text;
    if (kind == PackKind::edit) {
        const auto title = value(field(*author_mdb.root, "title_name"));
        text.title = make_edit_title(title.empty() ? value(field(original_mdb, "title_name")) : title);
    } else if (standalone || omnimix) {
        text.title = value(field(*author_mdb.root, "title_name"));
        if (!legacy)
            text.artist = value(field(*author_mdb.root, "artist_name"));
        text.cover = directory / "cover.png";
    }

    Stats actual{};
    DrumSamples drum_samples;
    std::array<std::string, 2> charts;
    const auto archive_prefix = "m" + number;
    if (omnimix) {
        const auto jacket = directory / ("img_jk" + number + ".tex");
        if (path_exists(jacket))
            text.cover = jacket;
        if (!legacy || path_exists(text.cover))
            check_path(text.cover, false);
        {
            const auto seq = read_file(directory / (archive_prefix + "_seq.ifs"), max_original_archive_size);
            require(seq.size() >= 36 && seq.starts_with("\x6c\xad\x8f\x89"), "invalid Omnimix SEQ archive");
            const auto members = ifs_members(seq);
            for (size_t i = 0; i < chart_names.size(); ++i) {
                if (const auto file = members.find(chart_names[i]); file != members.end())
                    charts[i] = file->second;
            }
            validate_standalone_archive(members, number, "seq", charts);
        }
        const auto bgm = read_file(directory / (archive_prefix + "_bgm.ifs"), max_original_archive_size);
        require(bgm.size() >= 36 && bgm.starts_with("\x6c\xad\x8f\x89"), "invalid Omnimix BGM archive");
        validate_standalone_archive(ifs_members(bgm), number, "bgm", charts, true);
    }
    for (size_t i = 0; i < charts.size(); ++i) {
        const auto path = directory / chart_names[i];
        if (!omnimix && path_exists(path))
            charts[i] = read_file(path);
        if (!charts[i].empty()) {
            try {
                validate_sq3(charts[i], id, i == 0, actual, standalone && i == 0 ? &drum_samples : nullptr);
            } catch (const std::exception& e) {
                throw std::runtime_error(chart_names[i] + ": " + e.what());
            }
        }
    }
    require(!charts[0].empty() || !charts[1].empty(), "expected a drum or guitar/bass SQ3");

    auto ratings = numbers(field(*author_mdb.root, "xg_diff_list"));
    const auto contains = numbers(field(independent ? *author_mdb.root : original_mdb, "contain_stat"));
    constexpr std::array part_names{"DM", "GF", "Bass"};
    if (standalone || omnimix) {
        const auto playable = [&](size_t offset) {
            return std::any_of(ratings.begin() + offset, ratings.begin() + offset + level_count,
                [](auto rating) { return rating > 0; });
        };
        require((contains[0] != 0) == (playable(0) || playable(10)) &&
                    (contains[1] != 0) == playable(5),
            "original contain_stat must match the enabled GF/Bass and DM difficulties");
    }
    if (!independent)
        require(has_master(actual), "same-ID EDIT requires a MASTER SQ3 block");
    bool normalized_drum_notes = false;
    for (size_t part = 0; part < part_count; ++part) {
        const auto supplied = read_notes(*author_notes.root, part);
        const size_t side = part == 0 ? 1 : 0;
        for (size_t level = 0; level < level_count; ++level) {
            const auto slot = rating_offsets[part] + level;
            const auto label = fmt::format("{} level {}", part_names[part], level);
            if (!independent && (level != master_level || !actual[part][master_level].present)) {
                ratings[slot] = old_ratings[slot];
                continue;
            }
            auto measured = actual[part][level];
            require(ratings[slot] == 0 || (contains[side] != 0 && measured.present),
                label + " enabled in MDB but missing a playable SQ3 block");
            if (!independent)
                require(contains[side] != 0 && ratings[slot] > 0, label + " requires the original instrument and a MASTER rating");
            measured.present = false;
            if (supplied[level] != measured) {
                require(part == 0 && normalize_legacy_drum_notes(author_notes, level, supplied[level], measured),
                    label + " notes_info.xml does not match SQ3");
                normalized_drum_notes = true;
            }
        }
    }

    Routes pack;
    Routes member_names;
    std::string playable_drums;
    if (independent) {
        require(std::any_of(ratings.begin(), ratings.end(), [](auto rating) { return rating > 0; }),
            "song has no enabled difficulty");
        if (standalone) {
            add_original_archive(pack, directory, base, number, "seq", charts, drum_samples, &playable_drums);
            add_original_archive(pack, directory, base, number, "bgm", charts, drum_samples);
            add_standalone_movie(pack, directory, number, *author_mdb.root);
        } else if (omnimix) {
            for (const auto* role : {"seq", "bgm"}) {
                const auto file = directory / fmt::format("{}_{}.ifs", archive_prefix, role);
                const auto split = directory / fmt::format("{}_{}-p0.ifs", archive_prefix, role);
                pack.emplace(istring(fmt::format("{}_{}.ifs", base, role)), istring(file.generic_string()));
                const bool has_split = path_exists(split);
                if (has_split)
                    check_path(split, false);
                pack.emplace(istring(fmt::format("{}_{}-p0.ifs", base, role)),
                    istring((has_split ? split : file).generic_string()));
            }
            if (scalar(*author_mdb.root, "xg_movie_disp_type") == 0 &&
                !path_exists(directory / ("mv" + number + ".wmv")) &&
                !path_exists(fs::path("data/product/movie/music") / ("mv" + number + ".wmv"))) {
                set_number(author_mdb.document, field(*author_mdb.root, "xg_movie_disp_type"), 4);
                set_number(author_mdb.document, field(*author_mdb.root, "xg_movie_disp_id"), 22);
            } else if (path_exists(directory / ("mv" + number + ".wmv"))) {
                add_standalone_movie(pack, directory, number, *author_mdb.root);
            }
        } else {
            borrow_edit_music(pack, member_names, base, number, scalar(original_mdb, "seq_id"));
            if (scalar(original_mdb, "xg_movie_disp_type") == 0) {
                const auto original = fmt::format("./data/product/movie/music/mv{:04}.wmv",
                    scalar(original_mdb, "music_id"));
                if (path_exists(original)) {
                    check_path(original, false);
                    pack.emplace(istring("product/movie/music/mv" + number + ".wmv"), istring(original));
                }
            }
        }
    }
    if (!playable_drums.empty())
        charts[0] = std::move(playable_drums);
    if (independent && !omnimix) {
        for (size_t i = 0; i < charts.size(); ++i) {
            if (!charts[i].empty())
                add_member(pack, base, "seq", chart_names[i], snapshot(charts[i], chart_names[i]));
        }
    }

    auto* new_mdb = copy_row(mdb.document, independent ? *author_mdb.root : original_mdb);
    auto* new_notes = copy_row(notes.document, independent ? *author_notes.root : *original_notes);
    if (!independent) {
        const auto values = fmt::format("{}", fmt::join(ratings, " "));
        field(*new_mdb, "xg_diff_list").value(mdb.document.allocate_string(values.c_str()));
        for (size_t part = 0; part < part_count; ++part) {
            if (!actual[part][master_level].present)
                continue;
            auto& target = notes_group(*new_notes, part);
            auto& original = field(target, "diff_level4");
            auto& edited = field(notes_group(*author_notes.root, part), "diff_level4");
            target.insert_node(&original, copy_row(notes.document, edited));
            target.remove_node(&original);
        }
        for (size_t i = 0; i < charts.size(); ++i) {
            if (i == 0 ? !actual[0][master_level].present
                       : !actual[1][master_level].present && !actual[2][master_level].present)
                continue;
            auto chart = std::make_shared<const std::string>(std::move(charts[i]));
            for (const auto* suffix : {"_seq.ifs/", "_seq-p0.ifs/"})
                planned_masters.emplace(istring(base + suffix + chart_names[i]), MasterOverride{chart});
        }
    }
    replace_row(mdb, !independent || (omnimix && scalar(original_mdb, "music_id") == id) ? &original_mdb : nullptr,
        new_mdb);
    replace_row(notes, original_notes, new_notes);
    planned.merge(pack);
    planned_member_names.merge(member_names);
    if (normalized_drum_notes)
        log_info("Customs {} converted legacy DM pad counts to native order", id);
    return text;
}

struct DemoSong {
    int id;
    int start_ms;
    int end_ms;
    bool operator==(const DemoSong&) const = default;
};
static_assert(sizeof(DemoSong) == 12);

using DemoPlaylist = std::array<DemoSong, 3>;
std::vector<DemoSong> demo_songs;
std::mt19937 demo_random;
unsigned char* native_demo_playlist = nullptr;
int64_t (*select_demo_title)() = nullptr;

bool write_demo_playlist(const DemoPlaylist& playlist) {
    DWORD protection;
    if (!VirtualProtect(native_demo_playlist, sizeof(playlist), PAGE_READWRITE, &protection))
        return false;
    std::memcpy(native_demo_playlist, playlist.data(), sizeof(playlist));
    DWORD ignored;
    if (!VirtualProtect(native_demo_playlist, sizeof(playlist), protection, &ignored))
        log_warning("Could not restore native Demonstration playlist protection");
    return true;
}

int64_t select_local_demo() {
    const auto slot = std::uniform_int_distribution<size_t>(0, demo_songs.size() - 1)(demo_random);
    const auto& song = demo_songs[slot];
    // The title initializer consumes one of three slots and caches the song and
    // time range for gameplay. Keep the original list for its other readers.
    DemoPlaylist previous;
    std::memcpy(previous.data(), native_demo_playlist, sizeof(previous));
    const DemoPlaylist current{song, song, song};
    if (!write_demo_playlist(current)) {
        log_warning("Could not provide a random local Demonstration song");
        return select_demo_title();
    }
    log_info("Customs Demonstration local draw {} from {} to {} ms", song.id, song.start_ms, song.end_ms);
    const auto result = select_demo_title();
    if (!write_demo_playlist(previous))
        log_warning("Could not restore native Demonstration playlist entries");
    return result;
}

bool has_song_archive(const Routes& planned, const std::string& base, const char* kind) {
    const auto archive = fmt::format("{}_{}.ifs", base, kind);
    const auto mapped = planned.find(istring(archive));
    const auto path = mapped == planned.end()
        ? fs::path("data") / archive : fs::path(mapped->second.c_str());
    std::error_code error;
    if (fs::file_size(path, error) <= 1024 || error)
        return false;
    std::ifstream input(path, std::ios::binary);
    char magic[4];
    return input.read(magic, sizeof(magic)) && std::memcmp(magic, "\x6c\xad\x8f\x89", sizeof(magic)) == 0;
}

size_t open_offline_catalog(Xml& mdb, const Xml& notes, const Routes& planned) {
    const auto charts = index_rows(*notes.root, "seq_info");
    size_t changed = 0;
    for (const auto& [id, song] : index_rows(*mdb.root, "mdb_data")) {
        if (!charts.contains(id))
            continue;
        const auto regions = numbers(field(*song, "disable_area"));
        if (std::none_of(regions.begin(), regions.end(), [](auto flag) { return flag == 0; }))
            continue;
        const auto ratings = numbers(field(*song, "xg_diff_list"));
        if (ratings.size() != part_count * level_count)
            continue;
        const auto has_ratings = [&](size_t part) {
            const auto start = ratings.begin() + part * level_count + 1;
            return std::any_of(start, start + level_count - 1, [](auto rating) { return rating > 0; });
        };
        const int flags = scalar(*song, "xg_seq_flag");
        const bool guitar = (flags & 1) != 0 && (has_ratings(0) || has_ratings(2));
        const bool drums = (flags & 8) != 0 && has_ratings(1);
        if (!guitar && !drums)
            continue;
        const int seq = scalar(*song, "seq_id");
        if (seq < 0)
            continue;
        const auto base = fmt::format("ifs_pack/d{:03}/m{:04}", seq / 10, seq);
        if (!has_song_archive(planned, base, "seq") || !has_song_archive(planned, base, "bgm"))
            continue;

        // M32 uses default_music when no server catalog is active. xg_secret
        // supplies the local secret chart list, which the server can replace.
        auto& defaults = field(*song, "default_music");
        auto& secret = field(*song, "xg_secret");
        const std::array<int64_t, 2> playable{guitar, drums};
        const auto old_defaults = numbers(defaults);
        const auto old_secret = numbers(secret);
        if (old_defaults.size() != playable.size() || old_secret.size() != playable.size())
            continue;
        const auto gf_secret = guitar ? 0 : old_secret[0];
        const auto dm_secret = drums ? 0 : old_secret[1];
        if (std::equal(old_defaults.begin(), old_defaults.end(), playable.begin()) &&
            old_secret[0] == gf_secret && old_secret[1] == dm_secret)
            continue;
        defaults.value(mdb.document.allocate_string(fmt::format("{} {}", playable[0], playable[1]).c_str()));
        secret.value(mdb.document.allocate_string(fmt::format("{} {}", gf_secret, dm_secret).c_str()));
        ++changed;
    }
    return changed;
}

void prepare_demo_playlist(const Xml& mdb, const Xml& notes, const Xml* phrases,
    const Routes& planned, const std::set<int>& loaded_customs, bool offline_probe) {
    constexpr unsigned native_playlist_rva = 0x5e7a60;
    constexpr unsigned select_demo_title_rva = 0x2316d0;
    constexpr DemoPlaylist stock{
        DemoSong{1986, 52500, 65500}, DemoSong{1965, 46300, 69000}, DemoSong{1984, 78500, 100500},
    };
    std::unique_ptr<Xml> original_phrases;
    if (!phrases) {
        original_phrases = std::make_unique<Xml>(fs::path("data") / phrase_path, "phrase_data");
        phrases = original_phrases.get();
    }
    const auto songs = index_rows(*mdb.root, "mdb_data");
    const auto summaries = index_rows(*notes.root, "seq_info");
    const auto scenes = index_rows(field(*phrases->root, "scene_data"), "scene_m_data");
    std::vector<DemoSong> local;
    const auto add_song = [&](int id, const DemoSong* original) {
        const auto song = songs.find(id);
        const auto summary = summaries.find(id);
        const auto scene = scenes.find(id);
        if (song == songs.end() || summary == summaries.end() || scene == scenes.end())
            return;
        // The native idle demo requests BASIC on both cabinet modes.
        const auto levels = numbers(field(*song->second, "xg_diff_list"));
        if (levels.size() != 15 || levels[1] <= 0 || levels[6] <= 0 ||
            read_notes(*summary->second, 0)[1].total <= 0 || read_notes(*summary->second, 1)[1].total <= 0)
            return;
        const int sequence = scalar(*song->second, "seq_id");
        if (sequence < 0)
            return;
        const auto base = fmt::format("ifs_pack/d{:03}/m{:04}", sequence / 10, sequence);
        if (!has_song_archive(planned, base, "seq") || !has_song_archive(planned, base, "bgm"))
            return;
        if (original) {
            local.push_back(*original);
            return;
        }
        const int count = scalar(*scene->second, "num");
        if (count < 2 || count > 16)
            return;
        const int last = scalar(*scene->second, fmt::format("address{}", count).c_str());
        if (last < 15000)
            return;
        const int start = std::clamp(scalar(*scene->second, "address2"), 0, last - 15000);
        local.push_back({id, start, start + 15000});
    };
    std::set<int> considered;
    const auto consider = [&](int id, const DemoSong* original = nullptr) {
        if (!considered.insert(id).second)
            return;
        try {
            add_song(id, original);
        } catch (const std::runtime_error& e) {
            log_warning("Customs Demonstration skipped song {}: {}", id, e.what());
        }
    };

    for (const int id : loaded_customs)
        consider(id);
    for (const auto& entry : stock)
        consider(entry.id, &entry);
    for (const auto& [id, unused] : songs)
        consider(id);
    if (local.empty()) {
        log_warning("Customs found no local songs with the charts and assets required by Demonstration");
        return;
    }

    log_info("Customs Demonstration pool: {} playable song(s)", local.size());
    if (offline_probe)
        return;

    auto* base = verified_game();
    native_demo_playlist = base + native_playlist_rva;
    require(std::memcmp(native_demo_playlist, stock.data(), sizeof(stock)) == 0,
        "native Demonstration playlist already modified");
    DemoPlaylist replacement;
    for (size_t slot = 0; slot < replacement.size(); ++slot)
        replacement[slot] = local[slot % local.size()];
    if (replacement != stock)
        require(write_demo_playlist(replacement), "could not open the native Demonstration playlist for writing");
    demo_random.seed(std::random_device{}());
    demo_songs.swap(local);
    if (MH_CreateHook(base + select_demo_title_rva, (LPVOID)select_local_demo, (LPVOID*)&select_demo_title) != MH_OK)
        log_warning("Could not hook random Demonstration selection");
}
}

const char* legacy_catalog_for(const std::filesystem::path& game_dll) {
    struct Build { uintmax_t size; const char* md5; const char* catalog; };
    constexpr Build builds[] = {
        {2039960, "c1e7a64d29416d251aadc7b3fc32cef6", "mdb_fz.xml"},
        {2124440, "5703072ea217242100e8ca050f1fc783", "mdb_gw.xml"},
        {2137752, "72bc600cf2b9902e40d42ee8cc33d142", "mdb_gw.xml"}
    };
    std::error_code error;
    if (!fs::is_regular_file(game_dll, error))
        return nullptr;
    const auto size = fs::file_size(game_dll, error);
    if (!error) {
        for (const auto& build : builds) {
            if (size == build.size && MD5()(read_file(game_dll)) == build.md5)
                return build.catalog;
        }
    }
    return nullptr;
}

void init_legacy_omnimix(const char* catalog, bool offline_probe) {
    constexpr auto root = "omnimix";
    fs::create_directory(root);
    check_path(root, true);
    const auto entries = package_entries(root);
    const auto catalog_path = std::string("product/xml/") + catalog;
    const auto export_catalog = [&](const std::string& bytes) {
#ifdef _WIN64
        if (!offline_probe && config.playlog_enabled) playlog::catalog(bytes);
#endif
        try {
            const auto output = fs::path(root) / "mdb.xml";
            if (!file_matches(output, bytes))
                write_atomic(output, bytes);
        } catch (const std::exception& e) {
            log_warning("Legacy Omnimix MDB export unavailable: {}", e.what());
        }
    };
    if (entries.empty()) {
        export_catalog(read_file(fs::path("data") / catalog_path));
        return;
    }
    Xml mdb(fs::path("data") / catalog_path, "mdb");
    Xml notes(fs::path("data") / notes_path, "seq_xg");
    Xml phrases(fs::path("data") / phrase_path, "phrase_data");
    auto& header = field(field(*mdb.root, "header"), "data");
    auto& scene = field(*phrases.root, "scene_data");
    const auto songs = index_rows(*mdb.root, "mdb_data");
    const auto stats = index_rows(*notes.root, "seq_info");
    const auto scenes = index_rows(scene, "scene_m_data");
    require(!songs.empty() && scalar(header, "format") == 203 && scalar(header,"record_sz") == 300 &&
        songs.size() == static_cast<size_t>(scalar(header,"record_nr")), "unexpected legacy MDB header");
    std::map<int, size_t> sequences;
    for (const auto& [_, row] : songs)
        ++sequences[scalar(*row, "seq_id")];
    fs::create_directory(fs::path(root) / "_cache");
    check_path(fs::path(root) / "_cache", true);
    struct CacheScope {
        CacheScope() { legacy_cache = true; }
        ~CacheScope() { legacy_cache = false; }
    } cache_scope;
    Routes planned, unused_members;
    MasterOverrides unused_masters;
    std::map<int, SongText> covers;
    size_t added = 0, phrase_added = 0;
    bool phrase_changed = false;
    for (const auto& entry : entries) {
        const auto number = entry.path().filename().string();
        const int id = *integer(number);
        if (id <= 0 || number.size() != 4)
            continue;
        try {
            auto song = songs.find(id);
            const bool exists = song != songs.end();
            const size_t capacity = std::string_view(catalog) == "mdb_fz.xml" ? 1850 : 2300;
            require(exists || songs.size() + added < capacity, "legacy MDB record capacity reached");
            require(!sequences.contains(id) || (exists && sequences.at(id) == 1 &&
                scalar(*song->second,"seq_id") == id), "sequence ID collision");
            auto previous = scenes.find(id);
            Node* phrase = nullptr;
            if (previous == scenes.end() || path_exists(entry.path() / "phrase_address_list.xml")) {
                Xml authored(entry.path() / "phrase_address_list.xml", "scene_m_data");
                validate_phrase(*authored.root, id);
                phrase = copy_row(phrases.document, *authored.root);
            }
            const auto stat = stats.find(id);
            auto text = load_pack(entry.path(), id, *(exists ? song : songs.begin())->second,
                stat == stats.end() ? nullptr : stat->second, mdb, notes, planned, unused_members,
                unused_masters, PackKind::omnimix, true).value();
            if (phrase) {
                auto* old = previous == scenes.end() ? nullptr : previous->second;
                scene.insert_node(old, phrase);
                if (old) scene.remove_node(old);
                else ++phrase_added;
                phrase_changed = true;
            }
            covers.emplace(id, std::move(text));
            added += !exists;
            // Wide native text archives use the id/at basename without the w suffix.
            for (const auto* kind : {"id", "at"}) {
                const auto member = fmt::format("img_{}{}.tex", kind, number);
                const auto source = entry.path() / member;
                try {
                    if (!path_exists(source))
                        continue;
                    const size_t height = kind == std::string_view("id") ? 64 : 48;
                    const auto raw = read_file(source, 64 + 628 * height * 4);
                    require(raw.size() == 64 + 628 * height * 4 && raw.starts_with("TXDT") &&
                        static_cast<uint8_t>(raw[16]) == 2 && static_cast<uint8_t>(raw[17]) == 0x74 &&
                        raw[18] == 0 && static_cast<uint8_t>(raw[19]) == height, "invalid legacy text texture");
                    planned.emplace(istring(fmt::format("product/jacket/img_{}w{:02}.ifs/{}", kind, id/100, member)),
                        istring(source.generic_string()));
                } catch (const std::exception& error) {
                    log_warning("Omnimix {} retains original {}: {}", id, member, error.what());
                }
            }
            log_info("Legacy Omnimix {} accepted", number);
        } catch (const std::exception& error) {
            log_warning("Legacy Omnimix {} skipped: {}", number, error.what());
        }
    }
    if (covers.empty()) {
        export_catalog(read_file(fs::path("data") / catalog_path));
        return;
    }
    const auto merged = index_rows(*mdb.root,"mdb_data");
    set_number(mdb.document, field(header,"record_nr"), static_cast<int>(songs.size() + added));
    export_catalog(mdb.serialize());
    for (const auto& [id, _] : covers)
        field(*merged.at(id),"disable_area").value("0 0 0");
    planned.emplace(istring(catalog_path), snapshot(mdb.serialize(), catalog));
    planned.emplace(istring(notes_path), snapshot(notes.serialize(),"notes_info.xml"));
    if (phrase_changed) {
        set_number(phrases.document, field(*phrases.root,"total_musicnum"), static_cast<int>(scenes.size()+phrase_added));
        planned.emplace(istring(phrase_path), snapshot(phrases.serialize(),"phrase_address_list.xml"));
    }
    prepare_original_covers(covers, planned, true);
    // AVS may present the mounted /data path before the archive has been mapped.
    for (const auto& [id, _] : covers) {
        for (const auto* kind : {"id", "at", "jk"}) {
            const auto mount = fmt::format("img_{}{}{:02}", kind, kind == std::string_view("jk") ? "" : "w", id / 100);
            const auto member = fmt::format("img_{}{:04}.tex", kind, id);
            const auto native = planned.find(istring(fmt::format("product/jacket/{}.ifs/{}", mount, member)));
            if (native != planned.end())
                planned.emplace(istring(mount + "/" + member), native->second);
        }
    }
    routes.swap(planned);
}

void init_gitadora_customs(bool offline_probe) {
#ifdef _WIN64
    HMODULE legacy_module = GetModuleHandleW(L"game.dll");
    fs::path legacy_path;
    if (legacy_module) {
        wchar_t path[32768]{};
        const auto size = GetModuleFileNameW(legacy_module, path, 32768);
        if (size && size < 32768)
            legacy_path = path;
    } else if (offline_probe && fs::is_regular_file("modules/game.dll")) {
        legacy_path = "modules/game.dll";
    }
    const bool legacy = offline_probe ? !legacy_path.empty() : avs_loaded_version == 1500;
    if (!offline_probe && config.hyper_random) {
        try {
            auto module = legacy ? legacy_module : GetModuleHandleW(L"gdxg.dll");
            hyper_random::install(reinterpret_cast<std::uint8_t*>(module), legacy, prepare_hyper_options);
        } catch (const std::exception& e) {
            option_routes.clear();
            log_warning("HYPER RANDOM inactive: {}", e.what());
        }
    }
    if (legacy) {
        const char* catalog = nullptr;
        try {
            if (!legacy_path.empty())
                catalog = legacy_catalog_for(legacy_path);
        } catch (const std::exception& e) {
            log_warning("Could not identify GITADORA build: {}", e.what());
        }
        if (!catalog)
            return;
        try {
            init_legacy_omnimix(catalog, offline_probe);
        } catch (const std::exception& e) {
            log_warning("Legacy Omnimix unavailable: {}", e.what());
        }
    }
    if (!offline_probe) {
        try {
            const auto settings = premium_config::load();
            if (!settings.enabled) {
                log_info("PREMIUM FREE disabled by [premium_free] enabled=0");
            } else {
                auto* game = reinterpret_cast<unsigned char*>(legacy ? legacy_module : GetModuleHandleW(L"gdxg.dll"));
                const bool extend = settings.max_stages > premium_history::native_rounds;
                if (!legacy) {
                    if (const auto* error = premium_layout::delta_error(game, extend))
                        throw std::runtime_error(std::string("incompatible M32-007 ") + error);
                }
                require(premium_history::install(game, settings.max_stages, settings.cycle_timer), "stage capture unavailable");
                if (extend && !premium_transfer::install(game)) {
                    premium_history::uninstall();
                    throw std::runtime_error("score transfer unavailable");
                }
                log_info("PREMIUM FREE: {} stages, {}", settings.max_stages,
                         extend ? "standard gameend, client-side history" : "native gameend");
            }
        } catch (const std::exception& e) {
            log_warning("PREMIUM FREE extension inactive: {}", e.what());
        }
    }
    if (legacy)
        return;
#endif
    try {
        auto mdb = Xml(fs::path("data") / mdb_path, "mdb");
        auto notes = Xml(fs::path("data") / notes_path, "seq_xg");
        auto& header = field(field(*mdb.root, "header"), "data");
        require(scalar(header, "format") == 205 && scalar(header, "record_sz") == 300,
            "unsupported GALAXY WAVE DELTA MDB");
        const auto songs = index_rows(*mdb.root, "mdb_data");
        const auto all_notes = index_rows(*notes.root, "seq_info");
        require(static_cast<int>(songs.size()) == scalar(header, "record_nr"), "MDB record_nr mismatch");
        require(!songs.empty(), "MDB has no row to validate custom metadata against");

        std::map<int, size_t> sequence_use;
        for (const auto& [_, song] : songs)
            ++sequence_use[scalar(*song, "seq_id")];

        fs::create_directory(customs_path);
        check_path(customs_path, true);
        fs::create_directory(cache_path);
        check_path(cache_path, true);
        Routes planned;
        Routes planned_member_names;
        MasterOverrides planned_masters;
        std::map<int, int> planned_artwork;
        std::map<int, std::string> planned_titles;
        std::map<int, SongText> planned_originals;
        std::set<int> loaded_customs;
        std::vector<int> loaded_omnimix;
        std::unique_ptr<Xml> phrases;
        RowIndex phrase_rows;
        bool artwork_ready = offline_probe;
        bool wide_ids_ready = offline_probe;
        bool phrases_changed = false;
        const auto load_phrases = [&] {
            if (phrases)
                return;
            auto xml = std::make_unique<Xml>(fs::path("data") / phrase_path, "phrase_data");
            phrase_rows = index_rows(field(*xml->root, "scene_data"), "scene_m_data");
            phrases = std::move(xml);
        };
        const auto authored_phrase = [&](const fs::path& dir, int id) {
            check_path(dir, true);
            auto xml = Xml(dir / "phrase_address_list.xml", "scene_m_data");
            validate_phrase(*xml.root, id);
            return copy_row(phrases->document, *xml.root);
        };
        const auto publish_phrase = [&](Node* phrase, Node* previous = nullptr) {
            if (!phrase)
                return;
            auto& scene = field(*phrases->root, "scene_data");
            scene.insert_node(previous, phrase);
            if (previous)
                scene.remove_node(previous);
            phrases_changed = true;
        };
        int loaded = 0;
        for (const auto& entry : package_entries(customs_path)) {
            const auto dir = entry.path().filename().string();
            const int id = *integer(dir);
            if (dir.size() == 5 && id < edit_start)
                continue;
            if (id > max_custom_id) {
                log_warning("Customs {} skipped: native song ID limit is {}", id, max_custom_id);
                continue;
            }
            try {
                if (id >= edit_start) {
                    const bool standalone = id >= original_start;
                    const int base_id = id - edit_start;
                    const auto original = standalone ? songs.begin() : songs.find(base_id);
                    require(original != songs.end(), "EDIT base song is absent from the original MDB");
                    require(!songs.contains(id) && !sequence_use.contains(id), "custom ID already in use");
                    require(songs.size() + planned_artwork.size() + planned_originals.size() < 2300,
                        "custom song would exceed 2300 MDB records");
                    load_phrases();
                    require(!all_notes.contains(id) && !phrase_rows.contains(id), "custom Notes or Phrase ID already in use");
                    if (!artwork_ready) {
                        prepare_edit_hooks();
                        artwork_ready = true;
                    }
                    Node* phrase = nullptr;
                    if (standalone || path_exists(entry.path() / "phrase_address_list.xml")) {
                        phrase = authored_phrase(entry.path(), id);
                    } else if (const auto stock = phrase_rows.find(base_id); stock != phrase_rows.end()) {
                        phrase = copy_row(phrases->document, *stock->second);
                        set_number(phrases->document, field(*phrase, "music_id"), id);
                    }
                    if (!wide_ids_ready && id > 0x3fff) {
                        extend_native_song_ids();
                        wide_ids_ready = true;
                    }
                    auto text = load_pack(entry.path(), id, *original->second, nullptr, mdb, notes,
                        planned, planned_member_names, planned_masters, standalone ? PackKind::original : PackKind::edit).value();
                    publish_phrase(phrase);
                    if (standalone) {
                        planned_originals.emplace(id, std::move(text));
                        log_info("Customs original {} accepted", id);
                    } else {
                        planned_artwork.emplace(id, base_id);
                        planned_titles.emplace(id, std::move(text.title));
                        log_info("Customs EDIT {} accepted, borrowing artwork from {}", id, base_id);
                    }
                    loaded_customs.insert(id);
                    ++loaded;
                    continue;
                }
                const auto song = songs.find(id);
                require(song != songs.end(), "song is absent from the original MDB");
                require(scalar(*song->second, "seq_id") == id && sequence_use.at(id) == 1,
                    "original sequence ID is shared or differs from the directory");
                const auto original_notes = all_notes.find(id);
                const auto result = load_pack(entry.path(), id, *song->second,
                    original_notes == all_notes.end() ? nullptr : original_notes->second, mdb, notes, planned,
                    planned_member_names, planned_masters);
                if (!result) {
                    log_info("Customs {} ignored: the original already has MASTER", dir);
                    continue;
                }
                loaded_customs.insert(id);
                ++loaded;
                log_info("Customs {} accepted", dir);
            } catch (const std::exception& e) {
                log_warning("Customs {} skipped: {}", dir, e.what());
            }
        }

        const auto omnimix_dir = fs::path(customs_path) / "omnimix";
        {
            size_t appended = planned_artwork.size() + planned_originals.size();
            for (const auto& entry : package_entries(omnimix_dir)) {
                const auto name = entry.path().filename().string();
                const auto id = integer(name);
                if (!id || *id <= 0 || *id >= edit_start || name != fmt::format("{:04}", *id))
                    continue;
                try {
                    require(!loaded_customs.contains(*id), "song ID already loaded from customs");
                    const auto stock = songs.find(*id);
                    const bool exists = stock != songs.end();
                    require(exists || songs.size() + appended < 2300, "custom song would exceed 2300 MDB records");
                    const auto references = sequence_use.find(*id);
                    require(references == sequence_use.end() || (exists && references->second == 1 &&
                        scalar(*stock->second, "seq_id") == *id), "Omnimix sequence ID is shared with another song");
                    load_phrases();
                    const auto stock_phrase = phrase_rows.find(*id);
                    auto* previous = stock_phrase == phrase_rows.end() ? nullptr : stock_phrase->second;
                    Node* phrase = nullptr;
                    if (path_exists(entry.path() / "phrase_address_list.xml") || !previous)
                        phrase = authored_phrase(entry.path(), *id);
                    if (!artwork_ready) {
                        prepare_edit_hooks();
                        artwork_ready = true;
                    }
                    const auto stock_notes = all_notes.find(*id);
                    auto text = load_pack(entry.path(), *id, *(exists ? stock : songs.begin())->second,
                        stock_notes == all_notes.end() ? nullptr : stock_notes->second, mdb, notes, planned,
                        planned_member_names, planned_masters, PackKind::omnimix).value();
                    publish_phrase(phrase, previous);
                    planned_originals.emplace(*id, std::move(text));
                    loaded_customs.insert(*id);
                    loaded_omnimix.push_back(*id);
                    appended += !exists;
                    ++loaded;
                    log_info("Customs Omnimix {} accepted", name);
                } catch (const std::exception& e) {
                    log_warning("Customs Omnimix {} skipped: {}", name, e.what());
                }
            }
        }

        const auto merged_songs = index_rows(*mdb.root, "mdb_data");
        const auto song_count = merged_songs.size();
        if (song_count != songs.size())
            set_number(mdb.document, field(header, "record_nr"), static_cast<int>(song_count));
        if (phrases_changed) {
            auto& scene = field(*phrases->root, "scene_data");
            int phrase_count = 0;
            for (auto* row = scene.first_node("scene_m_data"); row; row = row->next_sibling("scene_m_data"))
                ++phrase_count;
            set_number(phrases->document, field(*phrases->root, "total_musicnum"), phrase_count);
            planned.emplace(istring(phrase_path), snapshot(phrases->serialize(), "phrase_address_list.xml"));
        }
        if (!planned_artwork.empty())
            prepare_edit_thumbnails(planned_artwork, planned);
        prepare_original_covers(planned_originals, planned);
        // RapidXML parses in place, so read the untouched base again for a no-op export.
        const auto export_source = loaded ? mdb.serialize() : read_file(fs::path("data") / mdb_path);
        // Keep the authored region flags in the export. Clear them only in the game catalog.
        for (const int id : loaded_omnimix)
            field(*merged_songs.at(id), "disable_area").value("0 0 0 0");
        size_t opened = 0;
        try {
            opened = open_offline_catalog(mdb, notes, planned);
        } catch (const std::exception& e) {
            log_warning("Customs offline catalog unavailable: {}", e.what());
        }
        if (opened != 0 || !loaded_omnimix.empty()) {
            planned.emplace(istring(mdb_path), snapshot(mdb.serialize(), "mdb_gw_delta.xml"));
        } else if (loaded) {
            planned.emplace(istring(mdb_path), snapshot(export_source, "mdb_gw_delta.xml"));
        }
        if (opened != 0)
            log_info("Customs offline catalog updated {} song(s)", opened);
        if (loaded)
            planned.emplace(istring(notes_path), snapshot(notes.serialize(), "notes_info.xml"));
#ifdef _WIN64
        if (!offline_probe && config.playlog_enabled) playlog::catalog(export_source);
#endif
        const auto output = fs::path(customs_path) / "mdb.xml";
        bool exported = false;
        try {
            if (!file_matches(output, export_source))
                write_atomic(output, export_source);
            exported = true;
        } catch (const std::exception& e) {
            log_warning("Customs MDB export unavailable: {}", e.what());
        }
        routes.swap(planned);
        edit_member_names.swap(planned_member_names);
        master_overrides.swap(planned_masters);
        edit_artwork.swap(planned_artwork);
        edit_titles.swap(planned_titles);
        original_customs.swap(planned_originals);
        try {
            prepare_demo_playlist(mdb, notes, phrases.get(), routes, loaded_customs, offline_probe);
        } catch (const std::exception& e) {
            log_warning("Customs Demonstration playlist unavailable: {}", e.what());
        }
#ifdef _WIN64
        if (!offline_probe && config.song_search) {
            try {
                song_search::Catalog catalog;
                catalog.reserve(merged_songs.size());
                for (const auto& [id, row] : merged_songs) {
                    auto text = [row](const char* field) {
                        const auto* node = row->first_node(field);
                        return node ? value(*node) : std::string_view{};
                    };
                    catalog.push_back(song_search::song(id, text("title_name"), text("artist_name"),
                        text("title_ascii"), text("artist_title_ascii")));
                }
                song_search::install(std::move(catalog));
            } catch (const std::exception& e) {
                log_warning("SEARCH inactive: {}", e.what());
            }
        }
#endif
        log_info("Customs active: {} package(s), {} MDB records, export {}", loaded, song_count,
            exported ? output.generic_string() : "unavailable");
    } catch (const std::exception& e) {
        log_warning("Customs inactive: {}", e.what());
    }
}

std::optional<istring> gitadora_customs_path(const istring& path, istring_view avs_path) {
    auto match = routes.find(path);
    if (loading_original_art) {
        // ImageFS resolves the mounted texture path to its IFS member before
        // normal route matching. The native job still uses the mount path.
        std::string_view kind;
        if (avs_path == "/data/img_jk00/img_jk0000.tex")
            kind = "jk";
        else if (avs_path == "/data/img_idw00/img_id0000.tex")
            kind = "id";
        else if (avs_path == "/data/img_atw00/img_at0000.tex")
            kind = "at";
        if (!kind.empty()) {
            const auto target = original_art_path(loading_original_art, kind);
            match = routes.find(istring(target));
            if (match == routes.end())
                return istring("/data/" + target);
        }
    }
    std::optional<istring> target;
    if (const auto option = option_routes.find(path); option != option_routes.end()) {
        target = option->second;
    } else if (match != routes.end()) {
        target = match->second;
    } else if (const auto alias = edit_member_names.find(path); alias != edit_member_names.end()) {
        const auto slash = avs_path.find_last_of("/\\");
        if (slash != istring_view::npos)
            target = istring(avs_path.substr(0, slash + 1)) + alias->second;
    } else if (!avs_path.empty()) {
        const auto master = master_overrides.find(path);
        if (master != master_overrides.end()) {
            std::lock_guard lock(master_mutex);
            auto& entry = master->second;
            if (!entry.attempted) {
                try {
                    const auto name = istring(avs_path);
                    const auto file = avs_fs_open(name.c_str(), avs_open_mode_read(), 420);
                    // The archive might not have been mounted yet. A later read can retry.
                    if (!avs_file_open_ok(file))
                        return std::nullopt;
                    ScopeGuard close([=] { avs_fs_close(file); });
                    avs_stat stat{};
                    const bool sized = avs_fs_fstat(file, &stat) >= 0 && stat.filesize >= 32 &&
                        stat.filesize <= max_file_size;
                    std::string original(sized ? static_cast<size_t>(stat.filesize) : 0, '\0');
                    const auto size = sized ? avs_fs_read(file, original.data(), original.size()) : 0;
                    require(sized && size == original.size(), "could not read the original SQ3");
                    const auto slash = avs_path.find_last_of("/\\");
                    const auto filename = avs_path.substr(slash == istring_view::npos ? 0 : slash + 1);
                    const std::string member(filename.data(), filename.size());
                    const auto merged = append_missing_masters(original, *entry.chart, u32(*entry.chart, 20),
                        member.starts_with('d'));
                    if (merged)
                        entry.merged = snapshot(*merged, member);
                } catch (const std::exception& e) {
                    log_warning("Customs MASTER fallback for {}: {}", path, e.what());
                }
                entry.attempted = true;
            }
            target = entry.merged;
        }
    }
    if (!target)
        return std::nullopt;
    {
        std::lock_guard lock(reported_mutex);
        if (reported.insert(path).second)
            log_info("Customs {} -> {}", path, *target);
    }
    return target;
}

const char* gitadora_customs_title(uintptr_t return_rva, int id) {
    // Selection views pass title and artist through the same converter. These CALL
    // return addresses are the verified title fields at MDB row offset 0x7c.
    constexpr std::array<uintptr_t, 8> title_callers{
        0x31021e, 0x313038, 0x31ef84, 0x322b17, 0x326026, 0x32b085, 0x32b17e, 0x3eb0f2,
    };
    if (std::find(title_callers.begin(), title_callers.end(), return_rva) == title_callers.end())
        return nullptr;
    const auto match = edit_titles.find(id);
    return match == edit_titles.end() ? nullptr : match->second.c_str();
}

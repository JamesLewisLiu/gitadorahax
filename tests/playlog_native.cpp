// Local Windows integration probe: playlog_native.exe MODULES gNNNN.sq3 dNNNN.sq3
// Only this test maps the game without its entry point. Use the shipped DELTA
// GF and DM judgement routines. Inputs, renderer, downstream effects and the
// legacy games' inlined controller loop are fixtures, not real hardware.
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "../src/playlog_native.cpp"

void sink(const char*, const char*, ...) {}
log_formatter_t imp_log_body_info = sink, imp_log_body_warning = sink;

namespace {
using namespace playlog;
namespace fs = std::filesystem;
template <class T>
T& at(Byte* base, unsigned offset) {
    return *reinterpret_cast<T*>(base + offset);
}
struct Chart {
    std::vector<Byte> bytes;
    explicit Chart(const fs::path& path) {
        std::ifstream stream(path, std::ios::binary);
        bytes.assign(std::istreambuf_iterator<char>(stream), {});
        assert(bytes.size() >= 32 && !std::memcmp(bytes.data(), "SEQP", 4));
    }
    Byte* find(unsigned part, bool grid = false) {
        auto* start   = bytes.data();
        size_t offset = read<unsigned>(start, 16);
        for (unsigned i = 0; i < read<unsigned>(start, 24); ++i) {
            assert(offset + 48 <= bytes.size());
            const unsigned length = read<unsigned>(start, offset);
            const unsigned skip   = read<unsigned>(start, offset + 4);
            assert(length <= bytes.size() - offset && skip >= 16 && skip <= length - 32);
            auto* header = start + offset + skip;
            assert(!std::memcmp(header, "SQ3T", 4));
            if (header[21] == unsigned(grid) && (grid || header[23] == part)) {
                assert(chart_size(header, grid) * 64 + 32 <= length - skip);
                return header;
            }
            offset += length;
        }
        return nullptr;
    }
};
Byte* row;
Byte* ctx;
Byte* event;
int diff;
int expected_grade;
unsigned calls;
Byte* system_inputs;
I64 counted(unsigned, int grade) {
    assert(grade == expected_grade);
    ++at<int>(row, (profile->date == 2025122301 ? 8 : 12) + 4 * grade);
    // Native award sinks are fixtures. Check that the recorder sees their
    // *post*-score values, not the old value at function entry.
    const int offset = profile->date == 2025122301 ? 216 : profile->date == 2024022000 ? 176 : 224;
    auto& combo = at<int>(row, offset);
    combo = grade <= 2 ? combo + 1 : 0;
    auto& best = at<int>(row, profile->date == 2025122301 ? 28 : 32);
    best = std::max(best, combo);
    at<int>(row, final_score_field() - 4) += grade == miss ? 0 : 50;
    at<int>(row, final_score_field()) = at<int>(row, final_score_field() - 4) + 100;
    ++calls;
    return 19;
}
I64 delta_counted(unsigned player, I64 grade, I64, I64, char) {
    return counted(player, int(grade));
}
I64 no_display() { return 0; }
int drive(int seat, I64, char, unsigned option) {
    auto* player = image + profile->rows + seat * profile->stride;
    auto score   = reinterpret_cast<decltype(delta_score)>(image + profile->score.rva);
    if (expected_grade == miss) {
        if (event)
            event[60] = 1;
        assert(score(seat, 4, 0, 0, 1) == 19);
    } else if (read<int>(image, profile->instrument) == 1) {
        using Pick =
            I64 (*)(int, Byte*, Byte*, int, Byte*, Byte*, Byte*, int, int, int, char, char, char);
        reinterpret_cast<Pick>(image + 0x2744e0)(
            seat, player, row, event[48], event, nullptr, nullptr, diff, 0, 0, 0, 1, 0);
    } else if (option == 2) {
        using Pad = I64 (*)(int, Byte*, Byte*, int, Byte*, int, int, unsigned, int, char);
        at<int>(player, 19200) = 60;
        at<int>(player, 19204) = 200000;
        reinterpret_cast<Pad>(image + 0x274980)(
            seat, player, row, event[48], event, 0, std::abs(diff), read<unsigned>(event), 0, 1);
    } else {
        const auto grade =
            reinterpret_cast<int (*)(Byte*, int)>(image + 0x273c70)(event, std::abs(diff));
        reinterpret_cast<void (*)(int, int, int, I64, Byte*)>(image + 0x274430)(
            seat, grade, diff, 0, row);
        assert(score(seat, grade, 0, 0, 1) == 19);
    }
    return 42;
}
I64 legacy_drive(int seat, int) {
    if (event)
        event[60] = expected_grade == miss ? 1 : 2;
    at<int>(ctx, profile->timing + 40 * seat) = diff;
    assert(reinterpret_cast<decltype(legacy_score)>(image + profile->score.rva)(
               seat, expected_grade) == 19);
    return 42;
}

void play(Chart& source, unsigned part, unsigned seat, bool high_res) {
    auto* chart = source.find(part);
    assert(chart);
    const bool delta                    = profile->date == 2025122301;
    auto* seekers                       = image + profile->seeker;
    at<Byte*>(seekers, 0)               = source.find(0, true);
    auto* q                             = seekers + seeker_size * (part == 0 ? 1 : seat + 2);
    at<Byte*>(q, 0)                     = chart;
    at<unsigned>(q, 0x4010)             = 2047;
    at<unsigned>(q, 0x401c)             = 2;
    at<int>(image, profile->instrument) = part != 0;
    image[profile->active + seat]       = 1;
    const auto& l = layout(*profile);
    ctx[l.active + seat] = ctx[l.has_profile + seat] = 1;
    const char* name = seat ? "B\"2\\" : "\x83\x65\x83\x58\x83\x67";
    const char* title = seat ? "PLAYER 2" : "\x8f\xcc\x8d\x86";
    std::memcpy(ctx+l.name+32*seat, name, std::strlen(name)+1);
    std::memcpy(ctx+l.title+93*seat, title, std::strlen(title)+1);
    at<int>(ctx, l.skill + 12*seat) = seat ? 654321 : 876543;
    at<int>(ctx, l.skill + 12*seat + 8) = seat ? 654328 : 876550;
    at<int>(ctx, 4*(l.previous_rate+seat)) = seat ? 8000 : 9750;
    std::memset(ctx + 4*(l.history_meter + 64*seat),0,64*4);
    std::memset(ctx + 4*(l.current_meter + 64*seat),0,64*4);
    at<int>(ctx, 4*(l.history_meter+64*seat+(seat?63:2))) = 1;
    at<int>(ctx, 4*(l.history_meter+128+seat)) = 64;
    at<int>(ctx, 4*(l.current_meter+128+seat)) = 64;
    at<int>(image,l.pf_mode) = part == 0 ? 0 : 1;
    at<int>(image,l.pf_mode+4) = 1801;
    at<int>(ctx, 16)                    = 19; // repeated PF last slot
    row = image + profile->rows + profile->stride * seat + 19 * profile->row_size;
    std::memset(row, 0, profile->row_size);
    at<int>(row, profile->music) = read<int>(source.bytes.data(), 20);
    // The option tests separately exercise the native menu's apply path to these fields.
    const int mode = profile->date == 2024022000 ? (seat ? 1 : 3) : (seat ? 8 : 5);
    at<int>(image, profile->random_field + seat * profile->player_stride) = mode;
    auto_patch = true; // A mapped but unused patch must not mark this take as automatic.
    auto* settings = image + profile->random_field + seat * profile->player_stride - (delta ? 20 : 40);
    at<int>(settings, 4 * (delta ? 4 : 1)) = 11;
    at<int>(settings, 4 * (delta ? 21 : 6)) = -7;
    at<Byte*>(row,l.options_ptr) = settings;
    row[0] = row[1] = 1;
    at<int>(row,l.improvement) = seat ? 5 : 0;
    unsigned hits                = 0;
    const auto initial_calls     = calls;
    for (unsigned i = 0; i < chart_size(chart, false); ++i) {
        auto* e = chart + 32 + i * 64;
        if (read<unsigned>(e, 4) != 16 || (e[52] & 1))
            continue;
        at<int>(image,l.pf_mode+4) = hits == 1 ? 1800 : hits == 2 ? 1801 : 1801 + int(hits);
        event                          = e;
        e[60]                          = 0;
        const int tick                 = read<int>(e);
        at<Byte*>(q, 16 + 2047 * 8)    = e;
        at<Byte*>(q, 16)               = i + 1 < read<unsigned>(chart, 16) ? e + 64 : nullptr;
        static const int differences[] = {0, 4, -5, 15, -18, 23, -24, 30, -31, 0};
        diff                           = differences[hits % 10];
        if (hits > 10 && hits % 10 == 0)
            diff = tick % 11 - 5;
        const bool foot = !part && (e[48] == 2 || e[48] == 8);
        expected_grade  = hits % 10 == 9 ? miss
                          : std::abs(diff) < (part      ? 12
                                                 : foot ? 14
                                                        : 10)
                              ? 0
                          : std::abs(diff) < (part      ? 20
                                                 : foot ? 21
                                                        : 17)
                              ? 1
                          : std::abs(diff) < (part      ? 28
                                                 : foot ? 29
                                                        : 25)
                              ? 2
                              : 3;
        if (delta) {
            auto* snapshot = image + 0x304d50e8 + 20 * seat;
            at<unsigned>(snapshot, 0) = part ? e[48] : 0;
            at<unsigned>(snapshot, 12) = part ? (hits % 2 ? 0xc0 : 0xa0) : (1u << e[48]);
        }
        if (system_inputs) {
            // Private libsystem image only. Exercise the actual read-only exports.
            constexpr unsigned pads[] = {5, 6, 11, 7, 8, 9, 14, 16, 15};
            auto* state = system_inputs + seat * 20;
            at<unsigned>(state, 0) = ((e[48] & 15u) << 9) | ((e[48] & 16u) << 10);
            at<unsigned>(state, 12) = part ? (hits % 2 ? 0x120 : 0xa0) : 1u << pads[e[48]];
        }
        const float raw = high_res && diff ? diff + (diff > 0 ? 0.25f : -0.25f) : float(diff);
        if (high_res && expected_grade != miss) {
            auto input = reinterpret_cast<decltype(drum_input)>(image + async_drum.rva);
            input(e[48], e, raw, float(std::abs(diff)), 0, 0);
            assert((e[60] & 15) == 3);
        }
        if (delta)
            assert(reinterpret_cast<decltype(delta_pass)>(image + profile->pass.rva)(
                       seat, tick - diff, 0, high_res ? 2 : 1) == 42);
        else
            assert(reinterpret_cast<decltype(legacy_pass)>(image + profile->pass.rva)(
                       seat, tick - diff) == 42);
        ++hits;
        assert(plays[seat].take.random_mode == (part ? mode : -1));
        assert(!plays[seat].take.automatic && plays[seat].take.auto_patch_present);
        const auto& notes = plays[seat].take.hits;
        assert(notes.size() == hits && calls == initial_calls + hits);
        const auto& hit = notes.back();
        const auto& take = plays[seat].take;
        assert(take.option_count == (delta ? 64u : profile->date == 2024022000 ? 51u : 53u));
        assert(hit.frame_index == int(hits - 1));
        const auto& f = take.frames[hit.frame_index];
        assert(f.tick == tick - diff && f.speed == 11 && f.line == -7);
        assert(f.progress.score == hit.progress.score && f.progress.score == at<int>(row, final_score_field() - 4));
        if (part) assert(f.frets == e[48] && f.pick == (hits % 2 ? 1 : 2));
        if (!part) assert(f.pads == (1 << e[48]));
        assert(hit.event == int(i) && hit.tick == unsigned(tick) && hit.lane == e[48] &&
               hit.grade == expected_grade);
        if (expected_grade == miss)
            assert(std::isnan(hit.native_delta));
        else
            assert(hit.native_delta == raw);
    }
    assert(plays[seat].take.chart.size() == hits);
    assert(plays[seat].take.display.registered);
    assert(plays[seat].take.display.previous.good == ~(std::uint64_t{1} << (seat?63:2)));
    // Late mutations must not alter the recorded pre-play history or name.
    at<int>(ctx, 4*(l.history_meter+64*seat+(seat?63:2))) = 0;
    ctx[l.name+32*seat] = 'Z';
    // A stray input is not a chart miss. Never link it to a nearby note.
    event          = nullptr;
    expected_grade = miss;
    if (delta)
        on_delta_pass(seat, plays[seat].last_frame, 0, 0);
    else
        on_legacy_pass(seat, plays[seat].last_frame);
    assert(plays[seat].take.hits.back().event == -1);
    assert(hits && !plays[seat].take.grid.empty());
    std::printf("part=%u seat=%u high_res=%d: %u chart notes and one unmatched input\n", part, seat,
        high_res, hits);
}
} // namespace

static I64 fake_result_ui(Byte flag, I64 arg) {
    assert(flag==1 && arg==123);
    at<int>(image,0x2f5a690)=2;
    at<int>(image,0x2f5a694)=0;
    at<int>(image,0x2f5a6a0)=0;
    at<int>(image,0x2f5a6a4)=2;
    at<int>(image,0x2927bb4)=1700;
    return 456;
}

static void check_preview(Chart& source) {
    auto* q = image+profile->seeker+2*seeker_size;
    at<Byte*>(q,0) = source.find(1);
    at<int>(image,profile->instrument) = 1;
    image[profile->active] = 1;
    at<int>(ctx,16) = 0;
    at<int>(ctx,124) = 0;
    auto* slot = image+profile->rows;
    for (int id : delta_preview_ids) {
        at<int>(slot,profile->music) = id;
        Pass pass;
        prepare(pass,0,400,false);
        assert(!pass.play && plays[0].take.frames.empty());
    }
    // Reused seeker pointer, same player, same slot and clock.
    at<int>(slot,profile->music) = 1725;
    at<int>(ctx,124) = delta_preview_ids.back();
    image[0x3008c67f] = 1;
    Pass preview;
    prepare(preview,0,400,false);
    assert(!preview.play);
    image[0x3008c67f] = 0;
    Pass real;
    prepare(real,0,400,false);
    assert(real.play && real.play->take.music_id==1725 && real.play->take.frames.size()==1);
    at<int>(ctx,124) = 0;
    at<int>(slot,profile->music) = 1428;
    Pass reused;
    prepare(reused,0,401,false);
    assert(reused.play && reused.play->take.music_id==1428 && reused.play->take.frames.size()==1);
    finish(*reused.play,false);

    // The seeker may publish the address before populating the event count.
    auto* chart = source.find(1);
    const auto count = at<unsigned>(chart,16);
    at<unsigned>(chart,16) = 0;
    Pass rejected;
    prepare(rejected,0,402,false);
    assert(!rejected.play);
    at<unsigned>(chart,16) = count;
    Pass ready;
    prepare(ready,0,403,false);
    assert(ready.play && ready.play->take.frames.size()==1 && ready.play->events==count);
    finish(*ready.play,false);
}

static void metadata_cases() {
    assert(improved_meter({0,0},{1,1},false)==0);
    assert(improved_meter({1,1},{3,1},false)==1);
    assert(improved_meter({1,1},{2,1},false)==0);
    assert(improved_meter({0,2},{0,3},false)==1);
    assert(improved_meter({0,64},{~0ULL,63},false)==0);
    assert(improved_meter({},{1,1},true)==-1);
    Take guest{};
    auto empty=serialize(guest,"",true);
    assert(empty.find("\"player_name\":null")!=std::string::npos);
    assert(empty.find("\"history\":null")!=std::string::npos);
    assert(empty.find("\"pf_clock_60hz\":null")!=std::string::npos);
    guest.display.name.fill('x');
    assert(serialize(guest,"",true).find("\"player_name\":null")!=std::string::npos);
    guest.display.name.fill(0);
    guest.display.name[0] = char(0x81); // truncated CP932
    assert(serialize(guest,"",true).find("\"player_name\":null")!=std::string::npos);
    Take take{};
    take.part = 1;
    take.chart = {{3, 100, 480, 30, 3, 1}};
    for (int t = 0; t <= 165; t += 5) take.frames.push_back({t, 3, 0});
    auto& h = take.hits.emplace_back(Hit{3, 165, 100, 480, 30, 3, miss, unknown, true});
    h.frame_index = 33;
    auto& f = take.frames[20];
    auto expect = [&](const char* reason) {
        const auto text = serialize(take, "", true);
        assert(text.find(std::string("\"miss_reason\":\"") + reason + "\"") != std::string::npos);
        assert(text.find("\"phrase_status\"") == std::string::npos);
    };
    expect("FRETS_WITHOUT_PICK");
    f.frets = 1; f.pick = 1;
    expect("WRONG_FRETS_PICK");
    f.frets = 0; f.pick = 2;
    expect("PICK_WITHOUT_FRETS");
    for (auto& frame : take.frames) frame.frets = 0;
    take.chart[0].lane = 0;
    expect("PICK_MATCHED_FRETS"); // OPEN does not need a fret.
    f.pick = 0;
    expect("OPEN_WITHOUT_PICK");
    take.chart[0].lane = 3;
    expect("NO_INPUT");
    f.frets = -1;
    expect("UNRESOLVED");
    f.frets = 1; f.pick = 2;
    take.frames[19].pick = 1;
    expect("UNRESOLVED"); // two possible triggers
    take.frames[19].pick = 0;
    take.hits[0].event = -1;
    take.hits[0].candidate = 3;
    take.hits[0].frame_index = 20;
    expect("WRONG_FRETS_PICK");
    take.hits.push_back({4, 100, 100, 480, 0, 1, 0, 0.f, false, 20});
    expect("UNRESOLVED"); // don't reuse another note's pick
    const auto json = serialize(take, "", false);
    assert(json.find("\"identity\":\"R+G\"") != std::string::npos);
    assert(json.find("\"result\":null") != std::string::npos);
    assert(json.find("asset_animation_end") == std::string::npos);

    Take raw;
    raw.display.pf_mode = 1;
    raw.frames = {{-5, -1, -1, -1}, {7, 0, 1, 0, 11, -7, 0, {123, 4, 5}}};
    const auto missing = serialize(raw, "", false);
    assert(missing.find("\"pf_clock_60hz\":[null,0]") != std::string::npos);
    assert(missing.find("[-5,null,\"UNAVAILABLE\",null,0,0,0,null,null]") != std::string::npos);
    assert(missing.find("[7,0,\"UP\",0,123,4,5,null,null]") != std::string::npos);
    raw.option_count = 64;
    assert(serialize(raw, "", true).find("[7,0,\"UP\",0,123,4,5,11,-7]") != std::string::npos);
}

// This subset runs in the ordinary Meson suite without loading a game or AVS.
static void recording_cases() {
    using namespace playlog;
    std::array<Byte, 832> reused{};
    for (const auto& build : profiles) {
        profile = &build;
        Take take;
        take.music_id = 1725;
        at<int>(reused.data(), build.music) = 2843;
        at<int>(reused.data(), final_score_field()) = 123456;
        assert(!snapshot_result(take, reused.data()));
        assert(take.music_id == 1725 && take.result.score == 0);
    }

    // A lookup for an older event must not erase a newer colliding sample.
    std::vector<Byte> storage(64 * (queue_size + 1));
    auto* old = storage.data();
    auto* recent = old + queue_size * 64;
    assert(&sample(old) == &sample(recent));
    sample(recent) = {recent, 0, 1.25f};
    assert(std::isnan(drum_delta(old)));
    assert(drum_delta(recent) == 1.25f && std::isnan(drum_delta(recent)));

    // Two different final phases can coexist. Same-phase ambiguity must
    // still be left unlinked, and completed notes cannot become candidates.
    auto fixture = profiles[0];
    fixture.context = 0;
    fixture.timing = 0;
    profile = &fixture;
    std::array<Byte, 8> timing{};
    auto* context = timing.data();
    image = reinterpret_cast<Byte*>(&context);
    std::array<Byte, 32 + 2 * 64> chart{};
    auto* first = chart.data() + 32;
    auto* second = first + 64;
    first[4] = second[4] = 16;
    Play play;
    play.chart = chart.data();
    play.events = 2;
    play.take.part = 1;
    play.take.frames.push_back({0, 3, 1});
    snapshot_sequence(play);
    for (int grade : {miss, 0}) {
        play.take.hits.clear();
        first[60] = 1;
        second[60] = 2;
        Pass pass;
        pass.play = &play;
        pass.frame_index = 0;
        pass.pending[0] = first;
        pass.pending[1] = second;
        pass.count = 2;
        active_pass = &pass;
        observe(1, grade); // not this seat
        observe(0, grade);
        observe(0, grade == miss ? 0 : miss);
        observe(0, miss);
        assert(play.take.hits.size() == 3);
        assert(play.take.hits[0].event == (grade == miss ? 0 : 1));
        assert(play.take.hits[1].event == (grade == miss ? 1 : 0));
        assert(play.take.hits[2].event == -1);
        first[60] = second[60] = 2;
        pass.pending[0] = first;
        pass.pending[1] = second;
        observe(0, miss);
        assert(play.take.hits.back().candidate == -1);
        observe(0, 0);
        assert(play.take.hits.back().event == -1);
        active_pass = nullptr;
    }
    profile = nullptr;
    image = nullptr;
}

int wmain(int argc, wchar_t** argv) {
    metadata_cases();
    recording_cases();
    if (argc == 2 && std::wstring_view(argv[1]) == L"--self-test") {
        std::puts("PASS: Playlog metadata, MISS evidence, slot reuse, drum timing and simultaneous events");
        return 0;
    }
    assert(argc == 4);
    const fs::path modules(argv[1]);
    const bool delta = fs::exists(modules / L"avs2-core.dll");
    auto game = LoadLibraryExW((modules / (delta ? L"gdxg.dll" : L"game.dll")).c_str(), nullptr,
        DONT_RESOLVE_DLL_REFERENCES);
    assert(game && MH_Initialize() == MH_OK);
    if (!delta) {
        auto system = LoadLibraryExW((modules / L"libsystem.dll").c_str(), nullptr,
            DONT_RESOLVE_DLL_REFERENCES);
        assert(system);
        auto* base = reinterpret_cast<Byte*>(system);
        assert(reinterpret_cast<Byte*>(GetProcAddress(system, "?sys_input_neck1@@YAHH@Z")) == base + 0x4a60);
        system_inputs = base + 0x29b08;
    }
    install();
    assert(profile && image == reinterpret_cast<Byte*>(game));
    for (const auto& seat : plays) assert(seat.chip_index.capacity() >= max_events);
    for (int id : delta_preview_ids) assert(preview_id(id) == delta);
    assert(!preview_id(1725));
    if (delta) {
        // Substitute only audiovisual sinks on the two native judgement paths.
        for (unsigned rva : {0x3645f0, 0x36cf60})
            assert(MH_CreateHook(image + rva, (void*)no_display, nullptr) == MH_OK);
        image[0x8f7292] = 1;
        image[0x8f65a6] = 0;
    }
    assert(MH_EnableHook(MH_ALL_HOOKS) == MH_OK);
    ctx = at<Byte*>(image, profile->context);
    assert(ctx);
    legacy_pass  = legacy_drive;
    delta_pass   = drive;
    delta_score  = delta_counted;
    legacy_score = counted;
    result       = [] {};
    Chart strings(argv[2]), drums_chart(argv[3]);
    catalog(
        R"(<mdb><mdb_data><music_id>1725</music_id><seq_id>1725</seq_id><title_name>紅蓮の焔 · &quot;test&quot; &amp; sample</title_name></mdb_data></mdb>)");
    Take shared{};
    shared.music_id = 11111;
    catalog(R"(<mdb><mdb_data><music_id>11111</music_id><seq_id>1725</seq_id><title_name>Shared</title_name></mdb_data></mdb>)");
    assert(serialize(shared, "", true).find("\"seq_id\":1725,") != std::string::npos);
    auto flush = reinterpret_cast<decltype(result)>(image + profile->finish.rva);
    if (delta) {
        assert(result_init && ctx == image + 0x8f5540);
        check_preview(strings);
        result_init = fake_result_ui;
    }
    play(strings, 1, 0, false);
    play(strings, 2, 1, false);
    flush();
    flush();
    if (delta) {
        assert(plays[0].pending.result.achievement_record == 0);
        assert(plays[0].pending.result.phrase_record == 1);
        auto init=reinterpret_cast<decltype(result_init)>(image+0x39f5b0);
        assert(init(1,123)==456);
        assert(plays[0].pending.text.empty() && plays[1].pending.text.empty());
        // A second presentation callback must not change the previous take.
        assert(init(1,123)==456);
    }
    play(drums_chart, 0, 0, false);
    flush();
    if (delta) {
        // Skipping the result screen still leaves a complete early file.
        assert(!plays[0].pending.text.empty());
        const auto skipped = plays[0].pending;
        assert(fs::file_size(skipped.path) == skipped.text.size());
        play(drums_chart, 0, 0, true);
        assert(plays[0].pending.text.empty());
        std::ifstream saved(fs::path(skipped.path), std::ios::binary);
        const std::string actual((std::istreambuf_iterator<char>(saved)), {});
        assert(actual == skipped.text);
        flush();
    }
    assert(plays[0].take.hits.empty() && plays[1].take.hits.empty());
    // Two scored notes in one frame, in reverse chart order. No matching by
    // time alone, and no double consumption of the first changed event.
    auto* q     = image + profile->seeker + seeker_size;
    auto* chart = drums_chart.find(0);
    Byte* pair[2]{};
    for (unsigned i = 0; i < chart_size(chart, false); ++i) {
        auto* e = chart + 32 + i * 64;
        if (read<unsigned>(e, 4) != 16 || (e[52] & 1))
            continue;
        if (pair[0] && read<unsigned>(pair[0]) == read<unsigned>(e)) {
            pair[1] = e;
            break;
        }
        pair[0] = e;
    }
    assert(pair[1]);
    for (int i = 0; i < 2; ++i) {
        pair[i][60]                                = 0;
        at<Byte*>(q, 16 + 8 * ((2047 + i) % 2048)) = pair[i];
    }
    Pass simultaneous;
    prepare(simultaneous, 0, read<int>(pair[0]), false);
    active_pass = &simultaneous;
    for (int i : {1, 0}) {
        pair[i][60] = 2;
        observe(0, 1);
        assert(plays[0].take.hits.back().lane == pair[i][48]);
    }
    observe(0, 4);
    assert(plays[0].take.hits.back().event == -1);
    active_pass = nullptr;
    plays[0].take.hits.clear();
    assert(MH_Uninitialize() == MH_OK);
}

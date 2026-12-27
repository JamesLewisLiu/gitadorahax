#include "premium_transfer.hpp"
#include "premium_history.hpp"
#include "premium_stage.hpp"
#include "log.hpp"
#include "3rd_party/MinHook.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <mutex>
#include <string_view>
#include <windows.h>

namespace premium_transfer {
namespace {
using Byte = std::uint8_t;
using Node = void*;
using Prop = void*;

struct PropertyApi {
    Prop (*owner)(Node);
    Node (*traverse)(Node, int);
    int (*name)(Node, char*, unsigned);
    int (*read)(Prop, Node, const char*, int, void*, unsigned);
    Node (*create)(Prop, Node, int, const char*, ...);
    Node (*remove)(Node);
    Node (*clone)(Prop, Node, Node, bool);
    unsigned (*flags)(Prop, unsigned, unsigned);
};
PropertyApi avs{};
// The older releases build the job in game.dll and accept/write it in libshare-pj.dll.
struct Layout {
    unsigned game_time, game_size, share_time, share_size;
    unsigned builder, acceptor, writer, queue, mode;
    unsigned payload_size, analysis, analysis_size;
};
constexpr Layout layouts[] = {
    {0x65c44dda, 0x2719000, 0x65c44dad, 0x53cd000, 0x5c4d0, 0xc1b0, 0x8ed0,
     0xddceb0, 0x171880, 0x15718, 0, 0},
    {0x67a4777e, 0x2692000, 0x67a4775e, 0x5492000, 0x5a2d0, 0x8330, 0x4210,
     0xdd19c0, 0x17f810, 0x15590, 0x3d0710, 192 + 30 * 176},
    {0x67fc856a, 0x2695000, 0x67fc8549, 0x5496000, 0x5a1a0, 0x8330, 0x4210,
     0xdd4a30, 0x181818, 0x15590, 0x3d3780, 192 + 30 * 176},
    {0x69435e80, 0x35b68000, 0, 0, 0x34d9b0, 0x47c1b0, 0x47c620,
     0x2ffc9350, 0x15ee8bb8, 95216, 0x300966e0, 192 + 30 * 184},
};
const Layout* layout;
Byte* game;
std::array<void*, 3> sites;
bool matches(Byte* image, unsigned timestamp, unsigned size) {
    if (!image) return false;
    const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image + dos->e_lfanew);
    return nt->Signature == IMAGE_NT_SIGNATURE && nt->FileHeader.TimeDateStamp == timestamp
        && nt->OptionalHeader.SizeOfImage == size;
}
void* (*build)();
std::int64_t (*accept)(const void*);
bool (*serialize)(void*, Node);

struct Ticket {
    premium_history::Capture captured;
    std::string instrument;
    // The original builder returns the same mutable buffer for every queue entry.
    alignas(16) std::array<Byte, 95216> payload;
    // GW and later point to a mutable stage_analyze header and 30 entries.
    // FUZZ UP keeps its gameend data inline.
    alignas(8) std::array<Byte, 192 + 30 * 184> analysis;
};
using TicketPtr = std::shared_ptr<Ticket>;
constexpr unsigned queue_slots = 8;
std::array<TicketPtr, queue_slots + 1> queued{};
// Retain the last accepted payload through cleanup: the native resend path can
// reuse its staged buffer until the next successful accept.
TicketPtr active;
std::mutex guard;

bool is_queued(const void* buffer) {
    const Byte* job = game + layout->queue;
    for (unsigned i = 0; i < queue_slots; ++i, job += 88) {
        int state;
        const void* argument;
        std::memcpy(&state, job + 4, sizeof(state));
        std::memcpy(&argument, job + 64, sizeof(argument));
        if (state && argument == buffer) return true;
    }
    return false;
}

void* on_build() {
    void* original = build();
    if (!original) return original;
    auto fallback = [original](const char* reason) {
        log_warning("PREMIUM FREE: using native gameend only ({})", reason);
        return original;
    };
    try {
        auto history = premium_history::capture();
        const bool extended = std::any_of(history.stage_numbers.begin(), history.stage_numbers.end(),
            [](const auto& stages) { return !stages.empty() && stages.back() > premium_history::native_rounds; });
        if (!extended) return original;
        std::lock_guard lock(guard);
        // Both native producers append immediately after this returns. Reclaim cancelled,
        // expired and queue-full jobs, keeping every still-referenced argument alive.
        for (auto& slot : queued)
            if (slot && !is_queued(slot->payload.data())) slot.reset();
        const auto free = std::find(queued.begin(), queued.end(), nullptr);
        if (free == queued.end()) return fallback("all gameend slots busy");
        auto ticket = std::make_shared<Ticket>();
        ticket->captured = std::move(history);
        // Native VER_GAME lookup: 0 selects DRUM, 1 selects GUITAR/BASS.
        int kind;
        if (layout->share_size) {
            const auto setting = *reinterpret_cast<int (**)(const char*)>(game + layout->mode);
            const auto value = setting("VER_GAME");
            if (value != 0x1000 && value != 0x2000) return fallback("unknown legacy instrument");
            kind = value == 0x1000;
        } else {
            kind = *reinterpret_cast<const int*>(game + layout->mode);
        }
        if (kind != 0 && kind != 1) return fallback("unknown instrument");
        ticket->instrument = kind ? "gf" : "dm";
        std::memcpy(ticket->payload.data(), original, layout->payload_size);
        if (layout->analysis_size) {
            const Byte* analysis;
            const auto pointer_offset = layout->payload_size - sizeof(analysis);
            std::memcpy(&analysis, ticket->payload.data() + pointer_offset, sizeof(analysis));
            if (analysis != game + layout->analysis) return fallback("unexpected stage analysis");
            std::memcpy(ticket->analysis.data(), analysis, layout->analysis_size);
            analysis = ticket->analysis.data();
            std::memcpy(ticket->payload.data() + pointer_offset, &analysis, sizeof(analysis));
        }
        *free = ticket;
        return ticket->payload.data();
    } catch (...) {
        return fallback("could not freeze the session");
    }
}

std::int64_t on_accept(const void* data) {
    std::lock_guard lock(guard);
    const auto status = accept(data);
    if (status != 0) return status; // preserve the in-flight job across busy rejections
    active.reset();
    for (const auto& ticket : queued) {
        if (ticket && ticket->payload.data() == data) {
            active = ticket;
            break;
        }
    }
    return status;
}

template<std::size_t N>
bool read_text(Prop prop, Node node, const char* path, int type, char (&out)[N]) {
    return avs.read(prop, node, path, type, out, N) > 0 && std::memchr(out, 0, N);
}

// Repeated siblings need AVS's append flag. Keep it scoped to the operation
// that creates the stage, just as the native gameend writer does.
constexpr unsigned append_flag = 16;
constexpr int container = 1, s8 = 2, u8 = 3, s16 = 4, u16 = 5, s32 = 6, u64 = 9, boolean = 52;

bool named(Node node, const char* expected) {
    char name[64]{};
    return avs.name(node, name, sizeof(name)) >= 0 && std::strcmp(name, expected) == 0;
}

bool write_score(Prop prop, Node node, const premium_stage::Score& r) {
    // All four revisions use stage_no=8 for PF, including repeated charts.
    return avs.create(prop, node, u64, "date_ms", r.date_ms) &&
           avs.create(prop, node, u8, "stage_no", 8) &&
           avs.create(prop, node, s32, "musicid", r.musicid) &&
           avs.create(prop, node, u16, "seq", r.seq) &&
           avs.create(prop, node, s32, "new_skill", r.new_skill) &&
           avs.create(prop, node, boolean, "clear", r.clear) &&
           avs.create(prop, node, boolean, "fullcombo", r.fullcombo) &&
           avs.create(prop, node, boolean, "excellent", r.excellent) &&
           avs.create(prop, node, s32, "perc", r.perc) &&
           avs.create(prop, node, s8, "rank", r.rank) &&
           avs.create(prop, node, s32, "score", r.score) &&
           avs.create(prop, node, s32, "combo", r.combo) &&
           avs.create(prop, node, s32, "perfect", r.perfect) &&
           avs.create(prop, node, s32, "great", r.great) &&
           avs.create(prop, node, s32, "good", r.good) &&
           avs.create(prop, node, s32, "ok", r.ok) &&
           avs.create(prop, node, s32, "miss", r.miss) &&
           (!r.has_timing || (avs.create(prop, node, s32, "fast", r.fast) &&
                              avs.create(prop, node, s32, "slow", r.slow))) &&
           avs.create(prop, node, u64, "meter", r.meter) &&
           avs.create(prop, node, s16, "meter_prog", r.meter_prog) &&
           avs.create(prop, node, boolean, "is_new_meter", r.is_new_meter);
}

bool matches_stage(Prop prop, Node stage, const premium_stage::Score& score) {
    int id{};
    std::uint16_t seq{};
    std::uint64_t date{};
    return avs.read(prop, stage, "musicid", s32, &id, sizeof(id)) > 0 && id == score.musicid &&
           avs.read(prop, stage, "seq", u16, &seq, sizeof(seq)) > 0 && seq == score.seq &&
           avs.read(prop, stage, "date_ms", u64, &date, sizeof(date)) > 0 && date == score.date_ms;
}

struct PlayerPlan {
    Node player{};
    Node last{};
    std::vector<premium_stage::Score> missing;
};

bool plan_player(Prop prop, Node player, const std::vector<premium_history::Row>& rows, PlayerPlan& plan) {
    std::vector<Node> native;
    for (Node n = avs.traverse(player, 1); n; n = avs.traverse(n, 4))
        if (named(n, "stage")) native.push_back(n);
    if (native.size() >= rows.size()) return true;

    // Native rows are a prefix plus the last play in the reused slot. A late
    // second player can have just that last row, or no native rows at all.
    plan.player = player;
    std::size_t end = rows.size();
    auto tail = premium_stage::decode(rows.back());
    if (!tail) return false;
    if (!native.empty() && matches_stage(prop, native.back(), *tail)) {
        plan.last = native.back();
        native.pop_back();
        --end;
    }
    for (std::size_t i = 0; i < end; ++i) {
        auto score = premium_stage::decode(rows[i]);
        if (!score) return false;
        if (i < native.size()) {
            if (!matches_stage(prop, native[i], *score)) return false;
        } else {
            plan.missing.push_back(*score);
        }
    }
    return true;
}

bool extend_gameend(const Ticket& ticket, Node root) {
    const Prop prop = avs.owner(root);
    if (!prop) return false;
    // EA3 may wrap the method in <call> after serialization. When its model is
    // already present, check that it agrees with the instrument of the frozen credit.
    Node parent = avs.traverse(root, 0);
    char model[96]{};
    if (parent && read_text(prop, parent, "model@", 46, model)) {
        std::string_view name(model);
        auto first = name.find(':');
        auto second = first == name.npos ? name.npos : name.find(':', first + 1);
        if (second == name.npos || second + 2 >= name.size() || name[second + 2] != ':') return false;
        const char spec = name[second + 1];
        if ((ticket.instrument == "gf" && spec != 'A' && spec != 'C') ||
            (ticket.instrument == "dm" && spec != 'B' && spec != 'D')) return false;
    }
    std::array<PlayerPlan, 2> plans{};
    for (Node player = avs.traverse(root, 1); player; player = avs.traverse(player, 4)) {
        if (!named(player, "player")) continue;
        char no[8]{}, card[16]{};
        if (!read_text(prop, player, "card@", 46, card)) return false;
        if (std::strcmp(card, "use") != 0) continue;
        if (!read_text(prop, player, "no@", 46, no) || (std::strcmp(no, "1") && std::strcmp(no, "2")))
            return false;
        char refid[32]{};
        if (!read_text(prop, player, "refid", 11, refid) || std::strlen(refid) != 16) return false;
        const int seat = no[0] - '1';
        if (!plan_player(prop, player, ticket.captured.players[seat], plans[seat])) return false;
    }

    // Only retire each native tail once both seats have been built successfully.
    // Keep the original packet intact on allocation failure or a rejected plan.
    std::vector<Node> added;
    added.reserve(2 * premium_history::max_rounds);
    const auto old_flags = avs.flags(prop, 0, 0);
    auto append = [&](const PlayerPlan& plan, Node source) {
        avs.flags(prop, append_flag, append_flag);
        Node node = source ? avs.clone(prop, plan.player, source, true)
                           : avs.create(prop, plan.player, container, "stage");
        avs.flags(prop, old_flags & append_flag, append_flag);
        if (node) added.push_back(node);
        return node;
    };
    auto rollback = [&] {
        for (auto it = added.rbegin(); it != added.rend(); ++it) avs.remove(*it);
        return false;
    };
    for (const auto& plan : plans) {
        for (const auto& score : plan.missing) {
            Node node = append(plan, nullptr);
            if (!node || !write_score(prop, node, score)) return rollback();
        }
        if (plan.last && !append(plan, plan.last)) return rollback();
    }
    for (const auto& plan : plans)
        if (plan.last) avs.remove(plan.last);
    return true;
}

bool on_serialize(void* context, Node root) {
    // The game has one accepted network buffer. Serialize and accept share its
    // lock so a later credit cannot replace the identity while writing the two players.
    std::lock_guard lock(guard);
    if (!serialize(context, root)) return false;
    if (!active) return true;
    try {
        if (!extend_gameend(*active, root)) {
            log_warning("PREMIUM FREE: could not assemble all standard stage nodes; gameend rejected");
            return false;
        }
        log_info("PREMIUM FREE: {} standard gameend, P1={} P2={} (session {})", active->instrument,
                 active->captured.players[0].size(), active->captured.players[1].size(), active->captured.generation);
        return true;
    } catch (...) {
        return false;
    }
}

}
bool install(Byte* image) {
    if (!image || game) return false;
    const auto selected = std::find_if(std::begin(layouts), std::end(layouts), [image](const Layout& v) {
        return matches(image, v.game_time, v.game_size);
    });
    if (selected == std::end(layouts)) return false;
    const bool split = selected->share_size != 0;
    const auto core = GetModuleHandleW(split ? L"libavs-win64.dll" : L"avs2-core.dll");
    Byte* share = image;
    if (split) {
        share = reinterpret_cast<Byte*>(GetModuleHandleW(L"libshare-pj.dll"));
        if (!matches(share, selected->share_time, selected->share_size)) return false;
    }
    if (!core) return false;
    avs = {
        (decltype(avs.owner))GetProcAddress(core, split ? "XCd229cc000165" : "XCgsqzn00000ae"),
        (decltype(avs.traverse))GetProcAddress(core, split ? "XCd229cc000046" : "XCgsqzn00000a6"),
        (decltype(avs.name))GetProcAddress(core, split ? "XCd229cc000049" : "XCgsqzn00000a7"),
        (decltype(avs.read))GetProcAddress(core, split ? "XCd229cc000009" : "XCgsqzn00000af"),
        (decltype(avs.create))GetProcAddress(core, split ? "XCd229cc00002c" : "XCgsqzn00000a2"),
        (decltype(avs.remove))GetProcAddress(core, split ? "XCd229cc000028" : "XCgsqzn00000a3"),
        (decltype(avs.clone))GetProcAddress(core, split ? "XCd229cc00010a" : "XCgsqzn00000a4"),
        (decltype(avs.flags))GetProcAddress(core, split ? "XCd229cc000035" : "XCgsqzn000009a"),
    };
    if (!avs.owner || !avs.traverse || !avs.name || !avs.read || !avs.create || !avs.remove ||
        !avs.clone || !avs.flags) return false;
    sites = {image + selected->builder, share + selected->acceptor, share + selected->writer};
    const std::array<Byte, 8> normal = {0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x6c};
    auto writer_prefix = normal;
    if (split) writer_prefix.back() = 0x54;
    constexpr std::array<Byte, 8> accept_prefix = {0x40,0x53,0x48,0x83,0xec,0x20,0x83,0x3d};
    const std::array prefixes{normal, accept_prefix, writer_prefix};
    void* callbacks[] = {(void*)on_build, (void*)on_accept, (void*)on_serialize};
    void** originals[] = {(void**)&build, (void**)&accept, (void**)&serialize};
    for (unsigned i = 0; i < sites.size(); ++i)
        if (std::memcmp(sites[i], prefixes[i].data(), prefixes[i].size()) != 0) return false;
    for (unsigned i = 0; i < sites.size(); ++i) {
        if (MH_CreateHook(sites[i], callbacks[i], originals[i]) != MH_OK) {
            while (i) MH_RemoveHook(sites[--i]);
            return false;
        }
    }
    layout = selected;
    game = image;
    return true;
}

void uninstall() {
    if (!game) return;
    for (auto site : sites) MH_RemoveHook(site);
    std::lock_guard lock(guard);
    active.reset();
    queued.fill(nullptr);
    game = nullptr;
}
}

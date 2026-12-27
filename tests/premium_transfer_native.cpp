#include "../src/premium_transfer.cpp"
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

// Exercise the shipped game's request accept/release functions and serializer, and
// the shipped AVS property implementation. Only the input scores and credit header are fixtures.
namespace fixture {
using Byte = std::uint8_t;
alignas(16) std::array<Byte, 95216> staged;
unsigned credit = 1, length = 64;
int ver_game = 0x2000;
template<class T> T& at(Byte* p, size_t n) { return *reinterpret_cast<T*>(p + n); }
int music(unsigned i) { return int(credit * 100 + i); }
}

void sink(const char*, const char*, ...) {}
log_formatter_t imp_log_body_info = sink, imp_log_body_warning = sink;

namespace premium_history {
Capture capture() {
    Capture c;
    c.generation = fixture::credit;
    for (unsigned i = 1; i <= fixture::length; ++i) {
        for (int seat : {0, 1}) {
            if (seat && i != fixture::length) continue;
            auto& row = c.players[seat].emplace_back();
            row[0] = 1;
            fixture::at<int>(row.data(), 232) = fixture::music(i);
            fixture::at<int>(row.data(), 128) = 10000 + i;
            fixture::at<std::uint64_t>(row.data(), 304) = i;
            c.stage_numbers[seat].push_back(i);
        }
    }
    return c;
}
}

int wmain(int argc, wchar_t** argv) {
    using namespace fixture;
    using namespace premium_transfer;
    namespace fs = std::filesystem;
    assert(argc == 2 || argc == 3 || argc == 5);
    fs::path modules = argv[1];
    SetDllDirectoryW(modules.c_str());
    const bool legacy = fs::exists(modules/L"libshare-pj.dll") && !fs::exists(modules/L"avs2-core.dll");
    auto core=LoadLibraryW((modules/(legacy ? L"libavs-win64.dll" : L"avs2-core.dll")).c_str());
    auto img=(Byte*)LoadLibraryExW((modules/(legacy ? L"game.dll" : L"gdxg.dll")).c_str(),nullptr,DONT_RESOLVE_DLL_REFERENCES);
    auto share=legacy ? (Byte*)LoadLibraryExW((modules/L"libshare-pj.dll").c_str(),nullptr,DONT_RESOLVE_DLL_REFERENCES) : img;
    assert(core && img && share);
    auto setting = +[](const char* key) -> int { assert(std::strcmp(key,"VER_GAME")==0); return ver_game; };
    auto location = +[](int, const char*, void* out, unsigned n)->int { std::memset(out,0,n); return 0; };
    // Only runtime services reached by the native serializer and release are bound.
    // System debug dumps are off and the network location value is empty.
    auto bind = [&](Byte* image) {
        auto& pe=at<IMAGE_NT_HEADERS64>(image,at<unsigned>(image,0x3c));
        auto imports=(IMAGE_IMPORT_DESCRIPTOR*)(image+pe.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
        for (auto d=imports; d->Name; ++d) {
            const char* dll=(char*)image+d->Name;
            auto names=(IMAGE_THUNK_DATA64*)(image+d->OriginalFirstThunk);
            auto iat=(FARPROC*)(image+d->FirstThunk);
            for (size_t i=0; names[i].u1.AddressOfData; ++i) {
                auto address=names[i].u1.AddressOfData;
                const bool ordinal=IMAGE_SNAP_BY_ORDINAL64(address);
                const char* symbol=ordinal ? MAKEINTRESOURCEA(IMAGE_ORDINAL64(address)) : (char*)(image+address+2);
                FARPROC target=nullptr;
                if (!_stricmp(dll,legacy?"libavs-win64.dll":"avs2-core.dll")) {
                    target=GetProcAddress(core,symbol); assert(target);
                } else if (!_stricmp(dll,"libsystem.dll") && !ordinal) {
                    if (!std::strcmp(symbol,"sys_setting_get_param")) target=(FARPROC)setting;
                    if (!std::strcmp(symbol,"sys_debug_dip_get_param")) target=(FARPROC)+[](const char*) { return 0; };
                    if (!std::strcmp(symbol,"sys_code_get_model_code") || !std::strcmp(symbol,"sys_code_get_soft_id_code"))
                        target=(FARPROC)+[](){ return "M32"; };
                } else if (legacy && !_stricmp(dll,"libavs-win64-ea3.dll") && ordinal && IMAGE_ORDINAL64(address)==32) {
                    target=(FARPROC)location;
                } else if (!legacy && reinterpret_cast<Byte*>(iat+i)==img+0x585060) {
                    target=(FARPROC)location;
                }
                if (!target) continue;
                DWORD old,unused;
                assert(VirtualProtect(iat+i,sizeof(FARPROC),PAGE_READWRITE,&old));
                iat[i]=target;
                assert(VirtualProtect(iat+i,sizeof(FARPROC),old,&unused));
            }
        }
    };
    bind(img); if (legacy) bind(share);
    assert(MH_Initialize()==MH_OK && install(img));
    assert(MH_EnableHook(MH_ALL_HOOKS)==MH_OK);
    build=[]()->void* { return staged.data(); }; // fixture credit producer; retain actual accept/serialize
    auto firstRef = argc == 5 ? fs::path(argv[3]).string() : "1111111111111111";
    auto otherRef = argc == 5 ? fs::path(argv[4]).string() : "3333333333333333";
    assert(firstRef.size() == 16 && otherRef.size() == 16);
    const bool fuzz = legacy && layout->analysis_size == 0;
    const bool galaxy = legacy && layout->game_time == 0x67a4777e;
    const char* date = fuzz ? "2024022000" : galaxy ? "2025021201" : legacy ? "2025042300" : "2025100100";
    const auto dm_model = std::string("M32:J:D:A:") + date;
    const auto gf_model = std::string("M32:J:C:A:") + date;
    const auto release=(std::int64_t(*)(void*))(share+(fuzz ? 0xc430 : legacy ? 0x85b0 : 0x47bf60));
    auto setup=[&](const char* p1, bool p2Card=true){
        staged.fill(0);
        if (layout->analysis_size) at<void*>(staged.data(),layout->payload_size-8)=img+layout->analysis;
        std::memcpy(staged.data(),"game_mode",10);
        at<int>(staged.data(),36)=fuzz ? 204 : galaxy ? 220 : legacy ? 222 : 315;
        for (int p=0;p<2;++p) {
            auto* player=staged.data()+56+(fuzz?0xab70:legacy?0xaaa8:47576)*p;
            at<int>(player,0)=p+1;
            at<int>(player,4)=!p || p2Card;
            std::strcpy((char*)player+16,p?otherRef.c_str():p1);
            for (unsigned i = 0; i < 23; ++i) {
                auto* slot = player + (fuzz ? 0x4c14 : legacy ? 0x4c24 : 19588-56) + (fuzz ? 416 : 424) * i;
                at<int>(slot, 0) = -1;
                if (i >= std::min(length, 20u) || (p && i != 0)) continue;
                const auto round = (p || i == 19) ? length : i + 1;
                at<int>(slot, 0) = music(round);
                at<std::uint64_t>(slot - 12, 0) = round;
                at<int>(slot, 36) = 10000 + round;
            }
        }
    };
    auto make=(void*(*)(int,void*,unsigned))GetProcAddress(core,legacy?"XCd229cc000126":"XCgsqzn0000090");
    auto emit=(int(*)(void*,void*,unsigned))GetProcAddress(core,legacy?"XCd229cc000033":"XCgsqzn00000b8");
    auto size=(int(*)(void*))GetProcAddress(core,legacy?"XCd229cc000032":"XCgsqzn000009f");
    auto drop=(int(*)(void*))GetProcAddress(core,legacy?"XCd229cc00013c":"XCgsqzn0000091");
    // AVS uses its own heap when encoding the binary request.
    std::vector<Byte> cfgMemory(65536), heap(16u<<20);
    auto cfg=make(1|2|4|16,cfgMemory.data(),cfgMemory.size());
    auto cfgRoot=avs.create(cfg,nullptr,1,"config");
    avs.create(cfg,cfgRoot,11,"fs/root/device",".");
    avs.create(cfg,cfgRoot,11,"log/level","warning");
    avs.create(cfg,cfgRoot,52,"sntp/ea_on",0);
    auto logger=+[](const char*,unsigned,void*){};
    std::vector<Byte> standardHeap;
    if (legacy) {
        standardHeap.resize(heap.size());
        auto boot=(void(*)(void*,void*,size_t,void*,size_t,decltype(logger),void*))GetProcAddress(core,"XCd229cc0000aa");
        boot(cfgRoot,standardHeap.data(),standardHeap.size(),heap.data(),heap.size(),logger,nullptr);
    } else {
        auto boot=(int(*)(void*,void*,int,void*,decltype(logger),void*))GetProcAddress(core,"XCgsqzn0000129");
        assert(boot(cfgRoot,heap.data(),heap.size(),nullptr,logger,nullptr)==0);
    }
    auto write=[&](bool expect, const char* model, bool dump=false, unsigned capacity=0x180000) {
        std::vector<Byte> storage(capacity);
        void* prop=make(1|2|4|8|16,storage.data(),storage.size());
        auto call=avs.create(prop,nullptr,1,"call");
        if(model) assert(avs.create(prop,call,46,"model@",model));
        auto root=avs.create(prop,call,1,fuzz?"fuzzup_gameend":"galaxywave_gameend");
        assert(avs.create(prop,root,46,"method@","regist"));
        bool ok=on_serialize(nullptr,root);
        if(ok != expect) std::fprintf(stderr,"serializer: actual %d expected %d\n",ok,expect);
        assert(ok==expect);
        if (ok && active) {
            for (auto player = avs.traverse(root, 1); player; player = avs.traverse(player, 4)) {
                if (!named(player, "player")) continue;
                char no[8]{}, card[16]{};
                assert(read_text(prop, player, "card@", 46, card));
                if (std::strcmp(card, "use") != 0) continue;
                assert(read_text(prop, player, "no@", 46, no));
                const auto& rows = active->captured.players[no[0]-'1'];
                size_t seen = 0;
                for (auto n = avs.traverse(player, 1); n; n = avs.traverse(n, 4)) {
                    assert(!named(n, "pf64_id") && !named(n, "pf64_count"));
                    if (!named(n, "stage")) continue;
                    const auto score = premium_stage::decode(rows.at(seen++));
                    assert(score && matches_stage(prop, n, *score));
                    int value = 0;
                    assert(avs.read(prop, n, "score", 6, &value, sizeof(value)) > 0 && value == score->score);
                }
                assert(seen == rows.size());
            }
        }
        if (dump && argc>=3) {
            int bytes=size(prop);
            std::vector<Byte> output(bytes);
            assert(emit(prop,output.data(),bytes)==bytes && output[0]==0xa0);
            std::ofstream file(fs::path(argv[2]),std::ios::binary);
            file.write((char*)output.data(),bytes); assert(file.good());
        }
        drop(prop);
    };
    setup(firstRef.c_str());
    if (!legacy) at<int>(img,layout->mode)=0;
    if (layout->analysis_size) img[layout->analysis]=7;
    void* first=on_build();
    assert(first!=staged.data());
    if (layout->analysis_size) {
        img[layout->analysis]=8;
        assert(at<Byte*>((Byte*)first,layout->payload_size-8)[0]==7);
    }
    // Mark the native job pending, then build a later credit before it is accepted.
    auto* job=img+layout->queue;
    at<int>(job,4)=1;
    at<void*>(job,64)=first;
    ++credit; setup("2222222222222222",false); ver_game=0x1000; if (!legacy) at<int>(img,layout->mode)=1;
    void* second=on_build(); assert(second!=first);
    if (layout->analysis_size) assert(at<Byte*>((Byte*)first,layout->payload_size-8)[0]==7);
    assert(on_accept(first)==0);
    at<int>(job,4)=0; at<void*>(job,64)=nullptr;
    assert(on_accept(second)!=0);
    write(true,dm_model.c_str(),true);
    write(false, gf_model.c_str());
    write(false, nullptr, false, 4096);
    const auto clone = avs.clone;
    avs.clone = +[](Prop, Node, Node, bool) -> Node { return nullptr; };
    write(false, nullptr);
    avs.clone = clone;
    write(true, nullptr);
    release(nullptr);
    write(true, nullptr);
    assert(on_accept(second) == 0);
    write(true, gf_model.c_str());
    release(nullptr);
    ++credit;
    setup("", false);
    assert(on_accept(on_build()) == 0);
    write(false, nullptr);
    release(nullptr);
    for (unsigned rounds : {20u, 21u, 22u, 0u, 1u}) {
        ++credit;
        length = rounds;
        setup("2222222222222222", false);
        void* payload = on_build();
        assert((payload != staged.data()) == (rounds > 20));
        assert(on_accept(payload) == 0);
        assert(bool(active) == (rounds > 20));
        write(true, nullptr);
        release(nullptr);
    }
    drop(cfg);
    ((void(*)())GetProcAddress(core,legacy?"XCd229cc00001d":"XCgsqzn000012a"))();
    uninstall(); assert(MH_Uninitialize()==MH_OK);
    puts("PASS native gameend and AVS: sparse and overlapping credits, busy/retry, invalid model/refid, guest, 20/21/22 followed by 0/1.");
}

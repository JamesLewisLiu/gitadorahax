#include "premium_history.hpp"
#include "premium_stage.hpp"
#include "3rd_party/MinHook.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>

using Byte = std::uint8_t;
static bool skip_advance;
template<class T> T& field(Byte* p, unsigned i) { return *reinterpret_cast<T*>(p+i); }
struct Revision {
    unsigned stamp, next, store, commit, advance, reset, pack, completedFlag;
    unsigned mode, nativeCount, remaining, ctx, active, source, seatStride, profile, profileStride, rowSize, wireStart, wireSeat;
};
constexpr Revision revisions[]{
    {0x65c44dda,0x11b370,0x11b7d0,0x9d170,0x11b490,0x11a100,0x5bd10,0xf9f405,
     0xf9cd6c,0xf9f3dc,0xf9f3e4,0x1da568,0x262b95d,0x262bf20,281192,0xf9f428,2888488,736,19520,43888},
    {0x67a4777e,0x121f60,0x1222e0,0x95a50,0x122080,0x120df0,0x59b60,0xf31752,
     0xf2f0ec,0xf31728,0xf31730,0x1f2568,0x259f7ad,0x259fd70,282664,0xf31778,2292240,800,19536,43688},
    {0x67fc856a,0x121e60,0x1221e0,0x95920,0x121f80,0x120cf0,0x59a30,0xf347c2,
     0xf3215c,0xf34798,0xf347a0,0x1f5568,0x25a281d,0x25a2de0,282664,0xf347e8,2292240,800,19536,43688}
};
int wmain(int argc, wchar_t** argv) {
    assert(argc==3);
    auto base=(Byte*)LoadLibraryExW(argv[1],nullptr,DONT_RESOLVE_DLL_REFERENCES);
    assert(base);
    const auto& pe=field<IMAGE_NT_HEADERS64>(base,field<unsigned>(base,0x3c));
    const auto iter=std::find_if(std::begin(revisions),std::end(revisions),[&](auto& p){return p.stamp==pe.FileHeader.TimeDateStamp;});
    assert(iter!=std::end(revisions));
    const auto& r=*iter;
    const bool fuzz=r.rowSize==736;
    auto avs=LoadLibraryW(argv[2]); assert(avs);
    auto imports=(IMAGE_IMPORT_DESCRIPTOR*)(base+pe.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    for (auto d=imports;d->Name;++d) {
        auto names=(IMAGE_THUNK_DATA64*)(base+d->OriginalFirstThunk);
        auto iat=(FARPROC*)(base+d->FirstThunk);
        for(size_t i=0; names[i].u1.AddressOfData; ++i) {
            auto a=names[i].u1.AddressOfData;
            FARPROC fn=nullptr;
            if (!_stricmp((char*)base+d->Name,"libavs-win64.dll"))
                fn=GetProcAddress(avs,IMAGE_SNAP_BY_ORDINAL64(a)?MAKEINTRESOURCEA(IMAGE_ORDINAL64(a)):(char*)base+a+2);
            if (!IMAGE_SNAP_BY_ORDINAL64(a) && !strcmp((char*)base+a+2,"gd_dip_get_debug_dip_param"))
                fn=(FARPROC)+[](int){return int(skip_advance);};
            if(!fn)continue;
            DWORD old;assert(VirtualProtect(iat+i,8,PAGE_READWRITE,&old));iat[i]=fn;
            assert(VirtualProtect(iat+i,8,old,&old));
        }
    }
    assert(MH_Initialize()==MH_OK && premium_history::install(base) && MH_EnableHook(MH_ALL_HOOKS)==MH_OK);
    auto* ctx=field<int*>(base,r.ctx);
    for(int mode:{1,2,0}) {
        field<int>(base,r.mode)=mode;
        reinterpret_cast<void(*)()>(base+r.reset)();
        assert(premium_history::capture().players[0].empty());
        field<int>(base,r.mode+4)=100000;
        field<int>(base,r.remaining)=3;
        for(int n=1;n<=64;++n) {
            const int ix=field<int>(base,r.mode-8);
            ctx[4]=ix; ctx[fuzz?1888:1894]=0;
            for(int side=0;side<2;++side) {
                base[r.active+side]=1;
                Byte* s=base+r.source+side*r.seatStride+ix*r.rowSize;
                std::memset(s,0,r.rowSize);
                auto* pivot=s+(fuzz?376:424);
                s[0]=s[1]=1; s[8]=(n%7)==0;
                pivot[-260]=n%2; pivot[-259]=n%3!=0; pivot[-258]=n%2;
                field<int>(pivot-192,0)=1+(n%4);
                field<int>(pivot-180,0)=1000*side+n;
                field<int>(pivot-240,0)=8000+n;
                field<int>(pivot-292,0)=900000+n;
                field<int>(pivot-84,0)=100+n;
                field<int>(pivot-76,0)=1;
                pivot[-248]=n%6;
                field<std::uint64_t>(pivot-144,0)=0xf000000000000000ULL+n;
                field<std::uint16_t>(pivot-136,0)=n;
                field<std::uint64_t>(pivot-104,0)=1750000000000ULL+n;
                for(unsigned i=0;i<6;++i)field<unsigned>(s,12+i*4)=n+10*i;
                if(!fuzz) for(unsigned i=0;i<3;++i){field<unsigned>(s,40+4*i)=n+i;field<unsigned>(s,64+4*i)=n+7*i;}
                Byte* player=base+r.profile+r.profileStride*side;
                player[0]=player[3]=1;
                reinterpret_cast<void(*)(int,int,const void*)>(base+r.store)(side,ix,s);
            }
            reinterpret_cast<void(*)()>(base+r.commit)();
            reinterpret_cast<void(*)()>(base+r.commit)();
            auto saved=premium_history::capture();
            if(mode==0){assert(saved.players[0].empty());break;}
            assert(ix==std::min(n-1,19));
            base[r.completedFlag]=1;
            reinterpret_cast<void(*)(char,char)>(base+r.advance)(0,0);
            assert(field<int>(base,r.remaining)==(n==64?0:3));
            assert(field<int>(base,r.nativeCount)==(n==64?23:std::min(n,22)));
            assert(field<int>(base,r.mode+4)==(n==64?0:100000));
            for(int side=0;side<2;++side) {
                assert(saved.players[side].size()==(unsigned)n && saved.stage_numbers[side].back()==(unsigned)n);
                alignas(16) std::array<Byte,96000> wire{};
                reinterpret_cast<void(*)(void*,int)>(base+r.pack)(wire.data(),side);
                Byte* w=wire.data()+r.wireStart+r.wireSeat*side+(fuzz?416:424)*ix;
                const auto score = premium_stage::decode(saved.players[side].back());
                assert(score && score->has_timing == !fuzz);
                assert(score->date_ms == field<std::uint64_t>(w, 0));
                assert(score->musicid == side*1000+n && score->musicid == field<int>(w, 12));
                assert(score->seq == field<unsigned short>(w, 16));
                assert(score->new_skill == field<int>(w, 24));
                assert(score->clear == bool(w[28]) && score->fullcombo == bool(w[30]));
                assert(score->excellent == bool(w[31]) && score->perc == field<int>(w, 36));
                assert(score->rank == field<std::int8_t>(w, 44));
                assert(score->score == field<int>(w, 48) && score->combo == field<int>(w, 52));
                assert(score->perfect == field<int>(w, 68) && score->great == field<int>(w, 72));
                assert(score->good == field<int>(w, 76) && score->ok == field<int>(w, 80));
                assert(score->miss == field<int>(w, 84));
                if (!fuzz) assert(score->fast == field<int>(w, 88) && score->slow == field<int>(w, 92));
                assert(score->meter == field<std::uint64_t>(w, fuzz ? 112 : 120));
                assert(score->meter_prog == field<std::int16_t>(w, fuzz ? 120 : 128));
                assert(score->is_new_meter == bool(w[fuzz ? 138 : 146]));
            }
            if(n<64) reinterpret_cast<void(*)()>(base+r.next)();
        }
    }
    premium_history::uninstall();
    // At the configured cap the next scene must settle even if the game's
    // optional debug DIP skips its own remaining-stage bookkeeping.
    assert(premium_history::install(base, 2) && MH_EnableHook(MH_ALL_HOOKS) == MH_OK);
    field<int>(base, r.mode) = 1;
    reinterpret_cast<void(*)()>(base + r.reset)();
    field<int>(base, r.mode + 4) = 1800;
    field<int>(base, r.remaining) = 3;
    for (int i = 0; i < 2; ++i) {
        alignas(8) premium_history::Row row{1};
        reinterpret_cast<void(*)(int,int,const void*)>(base + r.store)(0, i, row.data());
        base[r.completedFlag] = 1;
        skip_advance = i == 1;
        reinterpret_cast<void(*)(char,char)>(base + r.advance)(0, 0);
        assert(field<int>(base, r.remaining) == (i ? 0 : 3));
        assert(field<int>(base, r.mode + 4) == (i ? 0 : 1800));
    }
    assert(premium_history::capture().players[0].size() == 2);
    premium_history::uninstall();assert(MH_Uninitialize()==MH_OK);
    puts("PASS: both timed modes, 64 rounds via native next-slot selection, both seats, native packed score fields, cap and untimed credit");
}

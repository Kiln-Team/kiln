// SPDX-License-Identifier: MIT
// Exercise the shared writer's permission guards without a game or native engine memory.
#include "../internal.h"
#include <cstdio>
#include <cstring>
namespace kb {
const KilnApi* g_api=nullptr;
const KilnZoneBoxApi* g_zone_box=nullptr;
Features F;
Layout L;
uintptr_t server_world(){return 123;}
bool tick_thread(){return true;}
bool g_readable=false;  // seh_copy copies from this test's own memory
bool seh_copy(void* to,const void* from,size_t n){if(g_readable)std::memcpy(to,from,n);return g_readable;}
void set_detail(const char*,...){}
}
namespace {
uintptr_t g_system=456;
uintptr_t KILN_CALL singleton(uintptr_t,KilnStr){return g_system;}
// The game's base zone entry (policy.cpp): min and max in 32.32 metres, the base's id, the altar.
struct Zone{int64_t min[3],max[3];uint8_t id[16];uint32_t altar;uint8_t rest[4];};
static_assert(sizeof(Zone)==72);
int64_t fixed(double m){return static_cast<int64_t>(m*4294967296.0);}
}
int main(){
    int total=0,failed=0;
    auto check=[&](bool ok,const char* name){++total;if(!ok){++failed;std::printf("FAIL %s\n",name);}};
    KilnApi api{};api.singleton=&singleton;kb::g_api=&api;
    const KilnVec3 lo{0,0,0},hi{1,1,1};KilnEntity altar=0;
    check(kb::touches_base(lo,hi,&altar),"unqualified base mapping conservatively refuses edits");
    kb::F.zones=true;
    check(kb::touches_base(lo,hi,&altar),"unreadable base list conservatively refuses edits");
    // write_blocks (since 0.2.0-dev.32.18): one base read for all of a call's blocks; unreadable refuses the first
    check(kb::first_touching_base({{lo,hi},{lo,hi}},&altar)==0,"an unreadable base list refuses a write_blocks call's first block");
    check(kb::first_touching_base({},&altar)==0,"no blocks: nothing to refuse");
    check(kb::zone_denies_box(42,lo,hi,KILN_GAMEPLAY_DENY_BUILD)!=0,"RespectZones cannot silently allow a missing zone check");
    check(kb::zone_denies_box(42,lo,hi,0)==0,"empty action does not require a zone checker");
    // Two bases: 10..30 m on every axis, and 40..50 m. Cells are 0.5 m.
    Zone zones[2]={};
    for(int a=0;a<3;++a)zones[0].min[a]=fixed(10),zones[0].max[a]=fixed(30),zones[1].min[a]=fixed(40),zones[1].max[a]=fixed(50);
    zones[0].altar=7;zones[1].altar=8;
    uint64_t list[3]={reinterpret_cast<uint64_t>(zones),2,2};
    g_system=reinterpret_cast<uintptr_t>(list);kb::g_readable=true;
    kb::L.bzs_bases=0;kb::L.zone_entity=64;
    const KilnVec3 middle{20,20,20};
    for(int axis=0;axis<3;++axis)for(const bool high:{false,true}){
        // the row of cells right outside this face, then the one right inside it
        const auto row=[&](double from,KilnVec3* a,KilnVec3* b){*a=middle;*b={20.5,20.5,20.5};(&a->x)[axis]=from;(&b->x)[axis]=from+.5;};
        KilnVec3 a,b;altar=0;
        row(high?30:9.5,&a,&b);
        check(!kb::touches_base(a,b,&altar)&&altar==0,"cells that only share a face with a base are outside it");
        KilnVec3 c,d;row(high?29.5:10,&c,&d);
        check(kb::touches_base(c,d,&altar)&&altar==7,"cells one row further in are inside the base");
        altar=0;
        check(kb::first_touching_base({{a,b}},&altar)==1&&altar==0,"write_blocks: a block that only shares a face is outside");
        check(kb::first_touching_base({{a,b},{c,d}},&altar)==1&&altar==7,"write_blocks: the block further in is the one refused");
    }
    check(!kb::touches_base({9.5,9.5,9.5},{10,10,10},&altar),"a shared corner is outside");
    check(kb::touches_base({9.5,20,20},{10.5,20.5,20.5},&altar)&&altar==7,"half in is inside");
    check(kb::touches_base({0,0,0},{60,60,60},&altar),"a box round a base touches it");
    check(kb::touches_base({30,30,30},{40.5,40.5,40.5},&altar)&&altar==8,"from one base's corner into the next one");
    std::printf("block policy: %d passed, %d failed\n",total-failed,failed);return failed?1:0;
}

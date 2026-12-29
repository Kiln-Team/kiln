// SPDX-License-Identifier: MIT
// Standalone C++17, no test framework, game data or allocator required by the solver.
#include "strand_pose.h"
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <limits>
#include <array>
#include <memory>
#include <thread>
#include <vector>

namespace {
using namespace kiln::strands::v1;
using namespace kiln::strands::v1::detail;
constexpr float pi = 3.14159265358979f;
#define REQUIRE(x) do { if(!(x)) { std::fprintf(stderr, "failed at %d: %s\n", __LINE__, #x); std::abort(); } } while(false)
void turn(float* q, V axis, float angle) {
    axis=axis*std::sin(angle*.5f);
    q[0]=axis.x;q[1]=axis.y;q[2]=axis.z;q[3]=std::cos(angle*.5f);
}
void put(Joint& j,V p){j.place[0]=p.x;j.place[1]=p.y;j.place[2]=p.z;}
struct Rig {
    Joint bind[Game+Own]{},game[Game]{},out[Own]{};
    std::int16_t parent[Game+Own]{};
    Strand lines[MaxStrands]{};
    Collider caps[MaxColliders]{};
    Set def{0,0,0,parent,bind,lines,caps};
    Input in{Tick,game};
    alignas(state_alignment) unsigned char mem[160*1024];
    alignas(state_alignment) unsigned char buffer[96*1024];
    unsigned char* work=buffer;
    std::size_t bytesNeeded=0;
    unsigned tick=0;
    Rig(){parent[0]=-1;}
    Rig(const Rig&)=delete;
    Strand& strand(int anchor,int n,V root,V delta){
        int first=Game+def.own;
        REQUIRE(def.own+n<=Own && def.count<MaxStrands);
        Strand& t=lines[def.count++];
        t.rootJoint=std::uint16_t(first);
        t.tipJoint=std::uint16_t(first+n-1);
        for(int j=0;j<n;++j){
            parent[first+j]=std::int16_t(j?first+j-1:anchor);
            put(bind[first+j],j?delta:root);
        }
        def.own+=n;
        return t;
    }
    void init(){
        bytesNeeded=workspace_size(def);
        REQUIRE(bytesNeeded&&bytesNeeded<=sizeof buffer&&bytesNeeded%state_alignment==0);
        auto bytes=state_size(def);
        REQUIRE(bytes<=sizeof mem&&bytes%state_alignment==0);
        Check c=configure(mem,bytes,def);
        if(c.verdict==Verdict::refused)std::fprintf(stderr,"rejected %s %d\n",c.field,c.index);
        REQUIRE(c.verdict!=Verdict::refused);
        std::copy_n(bind,Game,game);
    }
    void run(){
        // Poison the full required slice with NaN and nonzero debug bytes on alternate steps.
        std::memset(work,(tick++%2)?0xff:0xcd,bytesNeeded);
        REQUIRE(step(mem,in,out,work));
        for(int i=0;i<def.own;++i){
            REQUIRE(reasonable(out[i]));
            auto q=quat(out[i].turn);
            REQUIRE(std::abs(dot(q,q)-1)<2.e-5f);
            const auto& rest=in.rest?in.rest[i]:(def.rest?def.rest[i]:bind[Game+i]);
            REQUIRE(len(vec(out[i].place)-vec(rest.place))<1.e-7f);
        }
    }
    V tip(int i=0) const {
        Pose p;
        const auto& t=lines[i];
        // Test rigs use contiguous branches, in the local space of their carrier.
        for(int j=t.rootJoint;j<=t.tipJoint;++j)p=compose(p,out[j-Game]);
        return p.p;
    }
};
void validation(){
    auto fixture=std::make_unique<Rig>(); Rig& r=*fixture;
    Strand& t=r.strand(17,10,{0,0,-.1f},{0,-.04f,0});
    auto bad=[&](const char* field){
        auto c=check(r.def);
        if(c.verdict!=Verdict::refused||!c.field||std::strcmp(field,c.field)) std::fprintf(stderr,"expected %s, got %s\n",field,c.field?c.field:"accepted");
        REQUIRE(c.verdict==Verdict::refused&&std::strcmp(field,c.field)==0);
    };
    const auto nan=std::numeric_limits<float>::quiet_NaN();
    r.def.version=2;bad("version");r.def.version=MotionVersion;
    r.parent[103]=103;bad("parents");r.parent[103]=102;
    t.tipJoint=102;bad("tipJoint");t.tipJoint=111;
    t.settings.lag.tip=3.1f;bad("lag");t.settings.lag.tip=1;
    t.settings.damping.middle=nan;bad("damping");t.settings.damping.middle=0;
    REQUIRE(check(r.def).verdict==Verdict::warning);t.settings.damping.middle=6;
    t.outward.x=nan;bad("outward");t.outward.x=0;
    t.support=-2;bad("support");t.support=0;bad("support");
    r.def.colliderCount=1;r.caps[0].a.x=nan;bad("a");
    t.colliderMask=0; // invalid optional orientation source falls back to the strand
    r.init();r.run();REQUIRE(r.tip().z<-.09f);
    t.colliderMask=1;r.caps[0].a.x=0;
    r.caps[0].jointB=999;bad("jointB");r.caps[0].jointB=1;
    auto n=state_size(r.def);
    REQUIRE(configure(r.mem,n-1,r.def).verdict==Verdict::refused);
    REQUIRE(configure(r.mem+1,n,r.def).verdict==Verdict::refused);
    r.init();r.run();
    r.game[17].turn[2]=nan;
    REQUIRE(!step(r.mem,r.in,r.out,r.work));
    REQUIRE(!std::memcmp(r.out,r.bind+Game,sizeof(Joint)*r.def.own));
    r.game[17]={};r.run();
    r.in.wind.x=nan;REQUIRE(!step(r.mem,r.in,r.out,r.work));r.in.wind={};
    // Feed a corrupt byte stream, even when the caller assumes all FP results are finite.
    volatile std::uint64_t source=0x7ff8000000000000ULL;
    std::uint64_t invalidTime=source;std::memcpy(&r.in.seconds,&invalidTime,sizeof invalidTime);
    REQUIRE(!step(r.mem,r.in,r.out,r.work));
    r.in.seconds=Tick;r.run();
    r.in.seconds=0;r.out[0].place[0]=123;
    REQUIRE(step(r.mem,r.in,r.out,r.work)&&r.out[0].place[0]==123);
    r.in.seconds=Tick;r.run();
    Settings tune;
    REQUIRE(settings(r.mem,0,tune)&&!settings(r.mem,-1,tune));
    tune.radius=nan;
    REQUIRE(set(r.mem,0,tune).verdict==Verdict::refused);
    REQUIRE(settings(r.mem,0,tune)&&tune.radius.root==.006f);
    REQUIRE(!push(r.mem,99,{})&&!push(r.mem,102,{0,0,nan}));
    r.strand(17,2,{},{0,-.01f,0});
    r.lines[1]=t;bad("overlap");
}
void rest_and_controls(){
    auto fixture=std::make_unique<Rig>(); Rig& r=*fixture;
    r.strand(17,19,{0,0,-.12f},{0,-.03f,-.003f});
    r.init();r.run();
    V rest=r.tip();
    for(int i=0;i<300;++i)r.run();
    REQUIRE(len(r.tip()-rest)<2.e-6f);
    REQUIRE(push(r.mem,103,{2,0,0}));
    for(int i=0;i<7;++i)r.run();
    REQUIRE(std::abs(r.out[0].turn[2])>.003f&&r.tip().x>.005f);
    auto moving=r.tip();
    hold(r.mem,true);REQUIRE(held(r.mem));
    for(int i=0;i<80;++i){r.in.world.place[0]+=.02;r.run();}
    REQUIRE(len(r.tip()-moving)<1.e-6f);
    Settings tune;
    REQUIRE(settings(r.mem,0,tune));
    tune.bendStiffness={18,14,12};tune.damping=8;tune.gravityScale=-.3f;
    REQUIRE(set(r.mem,0,tune).verdict==Verdict::ok);
    r.run();REQUIRE(len(r.tip()-moving)<1.e-6f);
    hold(r.mem,false);REQUIRE(!held(r.mem));
    for(int i=0;i<300;++i)r.run();
    REQUIRE(len(r.tip()-rest)<1.e-5f);
    r.in.wind={4,0,0};
    for(int i=0;i<100;++i)r.run();
    REQUIRE(r.tip().x>.0001f);r.in.wind={};
    REQUIRE(push(r.mem,-1,{2,0,0}));start_from_rest(r.mem);
    r.run();r.run();REQUIRE(len(r.tip()-rest)<1.e-5f);
    Joint clip[19];
    std::copy_n(r.bind+Game,19,clip);
    r.in.rest=clip;
    for(int i=1;i<=45;++i){
        turn(clip[0].turn,{1,0,0},pi*i/180);
        r.run();
    }
    REQUIRE(len(r.tip()-rest)>.3f);
    clip[1].place[1]=clip[1].place[2]=0;
    REQUIRE(!step(r.mem,r.in,r.out,r.work));
    r.in.rest=nullptr;r.run();
    REQUIRE(len(r.tip()-rest)<1.e-5f);
}
void settled_carrier(){
    for(int degrees:{20,60,120})for(bool capsule:{false,true}){
        auto fixture=std::make_unique<Rig>(); Rig& r=*fixture;
        const V drop{0,-.08f,0};
        auto& carrier=r.strand(17,3,drop,drop);
        auto& child=r.strand(Game+1,2,drop,drop);
        carrier.colliderMask=0;
        child.colliderMask=capsule?1:0;
        if(capsule){
            // Custom endpoints are in bind space, attached to the same carrier.
            r.caps[0]={Game+1,Game+1,{-.05f,-.32f,.02f},{.05f,-.32f,.02f},.052f};
            r.def.colliderCount=1;
        }
        if(degrees!=20){
            // A third level, offset from the swinging tip, also tests inherited roll.
            auto& third=r.strand(child.tipJoint,3,{.02f,0,.01f},drop);
            third.support=std::int16_t(r.def.colliderCount);
            third.colliderMask=1u<<third.support;
            r.caps[r.def.colliderCount++]={15,15,{-.1f,-.4f,0},{.1f,-.4f,0},.12f};
        }
        Joint rest[8];
        std::copy_n(r.bind+Game,r.def.own,rest);
        turn(rest[0].turn,{1,0,0},pi*degrees/180);
        if(degrees!=20)turn(rest[3].turn,{0,1,0},pi/3);
        r.def.rest=rest;
        r.init();
        Set solved=r.def;
        solved.rest=r.out;
        float worst=0,twist=0;
        auto check_step=[&]{
            r.run();
            for(int j=Game;j<Game+r.def.own;++j){
                Pose want=model(r.def,j,true),got=model(solved,j,true);
                worst=std::max(worst,len(want.p-got.p));
                twist=std::max(twist,len((inverse(want.q)*got.q).v));
            }
        };
        for(int i=0;i<180;++i)check_step();
        std::printf("carrier %d degrees, capsule %d, drift %.6f mm, rotation residual %.8f\n",
                    degrees,int(capsule),1000*worst,twist);
        std::fflush(stdout);
        REQUIRE(worst<=1.e-5f&&twist<=1.e-5f);
        Settings tune;
        REQUIRE(settings(r.mem,1,tune));
        tune.gravityScale=2;
        REQUIRE(set(r.mem,1,tune).verdict==Verdict::ok);
        r.in.rest=rest;
        for(int i=0;i<60;++i)check_step();
        r.in.rest=nullptr;
        REQUIRE(push(r.mem,child.tipJoint,{1,0,0}));
        for(int i=0;i<10;++i)r.run();
        REQUIRE(len(model(solved,child.tipJoint,true).p-model(r.def,child.tipJoint,true).p)>.001f);
        start_from_rest(r.mem);
        for(int i=0;i<60;++i)check_step();
        REQUIRE(!step(r.mem,r.in,r.out,nullptr));
        REQUIRE(!std::memcmp(r.out,rest,r.def.own*sizeof(Joint)));
        for(int i=0;i<60;++i)check_step();
        REQUIRE(worst<=1.e-5f&&twist<=1.e-5f);
    }
}
void neighbour(){
    // A loose strand and a braid both hang from the head. The capsule sits on
    // the braid, or spans two braids with different rotations and widths.
    auto run=[](float z,float scale,bool split,bool support,float outward){
        auto fixture=std::make_unique<Rig>(); Rig& r=*fixture;
        const V drop{0,-.08f,0};
        r.strand(17,3,drop,drop).colliderMask=0;
        if(split)r.strand(17,3,drop,drop).colliderMask=0;
        auto& loose=r.strand(17,3,{0,-.08f,z},drop);
        loose.colliderMask=1;
        if(support)loose.support=0;
        loose.outward.z=outward;
        auto end=std::uint16_t(split?Game+4:Game+1);
        r.caps[0]={Game+1,end,{-.05f,-.20f,0},{.05f,-.20f,0},.052f};
        r.def.colliderCount=1;
        Joint rest[9];
        std::copy_n(r.bind+Game,r.def.own,rest);
        turn(rest[0].turn,{1,0,0},support?pi/9:pi/3);
        rest[1].size[0]=scale;
        if(split){turn(rest[3].turn,{1,0,0},-pi/6);rest[4].size[0]=1.2f;}
        if(support)turn(rest[loose.rootJoint-Game].turn,{1,0,0},-pi/6);
        r.def.rest=rest;
        r.init();
        Set solved=r.def;
        solved.rest=r.out;
        float worst=0;
        for(int i=0;i<180;++i){
            r.run();
            for(int j=Game;j<Game+r.def.own;++j)
                worst=std::max(worst,len(model(solved,j,true).p-model(r.def,j,true).p));
        }
        std::printf("neighbour z %.2f, width %.1f, split %d, drift %.6f mm\n",z,scale,int(split),worst*1000);
        std::fflush(stdout);
        REQUIRE(worst<=1.e-5f);
        std::array<V,60> trace{};
        if(support)for(int i=0;i<60;++i){
            r.in.world.place[1]=.03*std::sin(.2*i);
            r.run();
            trace[i]=model(solved,loose.tipJoint,true).p;
        }
        return trace;
    };
    run(-.05f,1,false,false,0); // Clear by 5.5 mm at rest.
    run(-.10f,1,false,false,0); // Inside the capsule at rest.
    run(-.05f,1.5f,false,false,0);
    run(-.05f,1.5f,true,false,0);
    // The settled tip is on the +Z side of the support. Its bind tip is on -Z.
    auto automatic=run(-.05f,1,false,true,0);
    auto expected=run(-.05f,1,false,true,1);
    float error=0;
    for(int i=0;i<60;++i)error=std::max(error,len(automatic[i]-expected[i]));
    std::printf("neighbour support motion error %.6f mm\n",1000*error);
    std::fflush(stdout);
    REQUIRE(error<=1.e-5f);
}
using Trace=std::array<V,49>;
Trace motion(int hz,double origin){
    auto fixture=std::make_unique<Rig>(); Rig& r=*fixture;
    r.strand(17,12,{0,0,-.12f},{0,-.038f,-.003f});
    r.init();r.in.world.place[0]=origin;
    r.run();
    r.in.seconds=1./hz;Trace a{};
    for(int k=1;k<=4*hz;++k){
        double time=k/double(hz);
        r.in.world.place[0]=origin+.05*std::sin(8*time);
        r.in.world.place[1]=.025*std::sin(12*time);
        r.in.world.place[2]=time*3;
        turn(r.game[17].turn,{0,1,0},.32f*float(std::sin(5*time)));
        r.run();
        if(k*12%hz==0)a[k*12/hz]=r.tip();
    }
    return a;
}
void rates_and_gaps(){
    Trace a=motion(30,0),b=motion(60,0),c=motion(144,0),d=motion(60,10000);
    float err=0,shift=0;
    for(int i=2;i<=48;i+=2){
        err=std::max({err,len(a[i]-b[i]),len(c[i]-b[i])});
        shift=std::max(shift,len(d[i]-b[i]));
    }
    std::printf("rates 30/60/144 Hz peak %.4f mm, 10 km origin shift %.6f mm\n",err*1000,shift*1000);
    REQUIRE(err<.001f&&shift<.0001f);
    for(double gap:{.13,.2,.30,.90,1.,1.1}){
        auto fixture=std::make_unique<Rig>(); Rig& r=*fixture;
        r.strand(17,15,{0,0,-.1f},{0,-.035f,0});
        r.init();r.run();
        V atRest=r.tip();
        for(int k=0;k<30;++k){r.in.world.place[0]+=.09;r.run();}
        REQUIRE(len(r.tip()-atRest)>.015f);
        for(int n=0;n<3;++n){
            r.in.seconds=gap;
            r.in.world.place[0]+=5.4*gap;
            turn(r.game[17].turn,{0,1,0},.3f*(n+1));r.run();
            float distance=len(r.tip()-atRest);
            REQUIRE(gap<=1 ? distance>.01f : distance<.00001f);
            if(n==0)std::printf("gap %.2fs, displacement %.2f mm\n",gap,distance*1000);
        }
        r.in.seconds=Tick;
        for(int i=0;i<120;++i){
            r.in.world.place[2]+=80*Tick;
            turn(r.in.world.turn,{0,1,0},4*pi*i/60);r.run();
        }
        REQUIRE(len(r.tip()-atRest)>.01f);
        r.in.world.place[0]+=500;
        r.run();REQUIRE(len(r.tip()-atRest)<.00001f);
    }
}
void mixed(){
    for(float scale:{.5f,1.f}){
        auto fixture=std::make_unique<Rig>(); Rig& r=*fixture;
        put(r.bind[17],{0,1.7f,0});
        put(r.bind[20],{0,1.6f,0});turn(r.bind[20].turn,{0,1,0},pi/2);
        put(r.bind[1],{0,.95f,0});
        // Jaw local -X is model forward. Tail and hair are behind.
        auto& beard=r.strand(20,14,{-.13f,0,0},{-.002f,-.031f,0});
        auto& tail=r.strand(1,12,{0,0,-.12f},{0,-.03f,-.025f});
        auto& hair=r.strand(17,19,{0,.05f,-.13f},{0,-.035f,-.005f});
        r.strand(tail.tipJoint,3,{0,0,0},{0,-.01f,0}).colliderMask=0;
        r.def.colliderCount=3;
        r.caps[0]={1,1,{-.1f,1.35f,0},{.1f,1.35f,0},.11f};
        r.caps[1]={1,1,{-.13f,1.35f,0},{.13f,1.35f,0},.14f};
        r.caps[2]={std::uint16_t(tail.tipJoint),std::uint16_t(tail.tipJoint),{0,.62f,-.395f},{0,.62f,-.395f},.02f};
        beard.support=0;beard.colliderMask=1;
        tail.colliderMask=1;hair.support=1;hair.colliderMask=7;
        r.init();
        for(auto& v:r.in.world.size)v=scale;
        r.run();
        V initial[3]={r.tip(0),r.tip(1),r.tip(2)};
        for(int i=0;i<180;++i)r.run();
        for(int k=0;k<3;++k)REQUIRE(len(r.tip(k)-initial[k])<1.e-5f);
        REQUIRE(rotate(quat(r.bind[20].turn),r.tip(0)).z>.12f&&r.tip(2).z<-.12f);
        for(int k=0;k<300;++k){
            float u=std::min(1.f,k/60.f);
            turn(r.in.world.turn,{0,1,0},pi*u);
            turn(r.game[0].turn,{1,0,0},-pi*.5f*std::clamp((k-60)/60.f,0.f,1.f));
            turn(r.game[17].turn,{1,0,0},pi*.25f*std::sin(k*.04f));
            r.run();
        }
        REQUIRE(r.tip(1).z<0);
        std::swap(r.lines[0],r.lines[3]);
        REQUIRE(check(r.def).verdict==Verdict::refused);
    }
}
V contact(int support,bool enabled,float scale){
    auto fixture=std::make_unique<Rig>(); Rig& r=*fixture;
    auto& t=r.strand(17,12,{0,.35f,-.12f},{0,-.035f,0});
    t.colliderMask=enabled?1u<<support:0;
    t.support=std::int16_t(support);
    r.def.colliderCount=32;
    r.caps[support]={15,15,{-.1f,0,0},{.1f,0,0},.11f};
    float thickness[Game];std::fill_n(thickness,Game,1.f);r.in.thickness=thickness;
    for(float& k:r.in.world.size)k=scale;
    r.init();r.run();
    for(int i=0;i<90;++i){
        r.game[15].place[2]=-.09f*std::min(i*.04f,1.f);
        thickness[15]=1.1f;r.run();
    }
    REQUIRE(r.tip().z<0);
    return r.tip();
}
void contacts_and_limits(){
    auto a=contact(0,true,1),b=contact(31,true,.5f),c=contact(0,false,1);
    REQUIRE(len(a-b)<.0001f&&a.z<c.z-.01f);
    for(int n:{2,3,8,153}){
        auto fixture=std::make_unique<Rig>(); Rig& r=*fixture;
        r.strand(15,n,{},{0,-(n==2?.01f:2.f)/(n-1),0});
        r.init();
        REQUIRE(push(r.mem,-1,{130,-100,50}));
        for(int i=0;i<80;++i)r.run();
        REQUIRE(len(r.tip())<=2.0001f);
    }
    auto fixture=std::make_unique<Rig>(); Rig& r=*fixture;
    for(int k=0;k<MaxStrands;++k)r.strand(0,2,{.01f*k,0,0},{0,-.15f,0});
    r.init();r.run();
    std::printf("76 pairs state %zu bytes\n",state_size(r.def));
}
void inventory(){
    auto fixture=std::make_unique<Rig>(); Rig& r=*fixture;
    r.strand(17,8,{0,0,-.12f},{0,-.045f,0});
    r.init();r.run();
    V p=r.tip();
    float worst=0;
    for(int frame=0;frame<240;++frame){
        int u=frame%60;
        turn(r.in.world.turn,{0,1,0},4*pi*(u<30?u:60-u)/60);
        r.run();
        worst=std::max(worst,len(r.tip()-p));p=r.tip();
    }
    std::printf("inventory, +/-720 deg/s, peak adjacent step %.3f mm\n",1000*worst);
    REQUIRE(worst<.04f);
    for(int frame=0;frame<300;++frame)r.run();
    REQUIRE(std::abs(r.tip().x)<1.e-5f);
    turn(r.game[17].turn,{1,0,0},pi*.25f);
    for(int frame=0;frame<300;++frame)r.run();
    // Tilted forward: the hanging tip moves back toward world down.
    REQUIRE(r.tip().z>-.10f);
}
void workspaces(){
    auto a=std::make_unique<Rig>(),b=std::make_unique<Rig>();
    a->strand(17,10,{0,0,.12f},{0,-.03f,0});
    for(int i=0;i<19;++i)b->strand(17,8,{.004f*i,0,-.1f},{0,-.03f,0});
    a->def.colliderCount=1;b->def.colliderCount=14;
    a->init();b->init();
    REQUIRE(a->bytesNeeded<b->bytesNeeded);
    auto run=[](Rig& r,int i){
        r.in.world.place[0]=std::sin(i*.12)*.1;r.run();
    };
    a->work=b->buffer;
    for(int i=0;i<120;++i){run(*a,i);run(*b,i);}
    V first=a->tip(),second=b->tip(18);
    REQUIRE(!step(a->mem,a->in,a->out,nullptr));
    REQUIRE(!std::memcmp(a->out,a->bind+Game,sizeof(Joint)*a->def.own));
    REQUIRE(!step(a->mem,a->in,a->out,b->buffer+1));
    a->work=a->buffer;
    a->init();b->init();
    auto loop=[&](Rig& r){for(int i=0;i<120;++i)run(r,i);};
    std::thread one(loop,std::ref(*a)),two(loop,std::ref(*b));
    one.join();two.join();
    REQUIRE(len(first-a->tip())==0&&len(second-b->tip(18))==0);
}
void benchmark(){
    auto fixture=std::make_unique<Rig>(); Rig& r=*fixture;
    for(int i=0;i<19;++i){
        auto& t=r.strand(17,8,{.013f*(i-9),1.76f,-.09f},{0,-.048f,-.009f});
        t.support=9;t.colliderMask=1023;t.outward={0,0,-1};
        t.settings.cohesion=.23f;t.settings.axisResponse={11.4f,1,2.8f};t.settings.lift=.64f;
    }
    r.def.colliderCount=14;
    for(int k=0;k<9;++k){
        float h=1.75f-.05f*k;
        r.caps[k]={15,16,{-.1f,h,0},{.1f,h,0},.085f};
    }
    r.caps[9]={15,15,{-.16f,1.36f,0},{.16f,1.36f,0},.234f};
    r.init();r.in.wind={3,0,1};
    using clock=std::chrono::steady_clock;
    constexpr int count=8000;
    std::vector<double> times(count); double total=0;
    for(int i=-1000;i<count;++i){
        float t=i/60.f;
        r.in.world.place[0]=.04*std::sin(9*t);
        r.in.world.place[1]=.02*std::sin(18*t);
        r.in.world.place[2]=5.35*t;
        turn(r.game[17].turn,{0,1,0},.22f*std::sin(8*t));
        auto before=clock::now();
        bool ok=step(r.mem,r.in,r.out,r.work);
        auto after=clock::now();
        REQUIRE(ok&&valid(quat(r.out[1].turn)));
        if(i>=0){
            times[i]=std::chrono::duration<double,std::micro>(after-before).count();
            total+=times[i];
        }
    }
    std::sort(times.begin(),times.end());
    std::printf("19 x 8 state %zu bytes, step us median %.2f mean %.2f p99 %.2f\n",
        state_size(r.def),times[count/2],total/count,times[99*count/100]);
    std::printf("19 x 8 workspace %zu bytes\n",workspace_size(r.def));
    r.def.own=10;r.def.count=1;
    std::printf("10 joints workspace %zu bytes\n",workspace_size(r.def));
    std::printf("10 joints state %zu bytes\n",state_size(r.def));
}
}
int main(){
    validation();rest_and_controls();settled_carrier();neighbour();rates_and_gaps();mixed();contacts_and_limits();inventory();
    workspaces();benchmark();
    std::puts("strand_pose tests passed");
}

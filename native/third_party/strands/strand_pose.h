// SPDX-License-Identifier: MIT
#pragma once
#include "line_solver.h"
#include <new>
namespace kiln::strands::v1 {
namespace detail {
inline V vec(const float* p) { return {p[0],p[1],p[2]}; }
inline V vec(Vec v) { return {v.x,v.y,v.z}; }
inline Q quat(const float* p) { return {vec(p),p[3]}; }
inline V mul(V a,V b) { return {a.x*b.x,a.y*b.y,a.z*b.z}; }
inline V div(V a,V b) { return {a.x/b.x,a.y/b.y,a.z/b.z}; }
inline bool scale_ok(V v) { return valid(v,100.f)&&v.x>.0001f&&v.y>.0001f&&v.z>.0001f; }
inline bool reasonable(const Joint& j) { return valid(quat(j.turn))&&valid(vec(j.place),100.f)&&scale_ok(vec(j.size)); }
struct Pose { Q q; V p; V size{1,1,1}; };
inline Pose compose(const Pose& a,const Joint& b) {
    return {unit(a.q*quat(b.turn)),a.p+rotate(a.q,mul(a.size,vec(b.place))),mul(a.size,vec(b.size))};
}
// Validation and configuration run once, before a full state is available.
// Walk one previously validated ancestry at a time, root first, to preserve
// rounding in composition without a large temporary pose array.
inline Pose model(const Set& s,int joint,bool settled=false){
    std::int16_t path[Game+Own];
    int count=0;
    for(int j=joint;j>=0;j=s.parents[j])path[count++]=std::int16_t(j);
    Pose p;
    while(count){
        int j=path[--count];
        p=compose(p,settled&&s.rest&&j>=Game?s.rest[j-Game]:s.bind[j]);
    }
    return p;
}
inline bool ok(const Pose& a) { return valid(a.p,1000.f)&&scale_ok(a.size)&&valid(a.q); }
inline Check refuse(const char* s,int i=-1,float a=0,float b=0) {return {Verdict::refused,s,i,a,b};}
inline bool between(float f,float a,float b){return finite(f)&&f>=a&&f<=b;}
inline bool between(Curve v,float a,float b) {
    return between(v.root,a,b)&&between(v.middle,a,b)&&between(v.tip,a,b);
}
} // namespace detail

inline Check check(const Settings& s) noexcept {
    using namespace detail;
    // Reject unsupported inputs at the cook boundary. Extreme but stable
    // combinations remain usable, with a separate recommendation.
    if(!between(s.bendStiffness,0,32))return refuse("bendStiffness",-1,0,32);
    if(!between(s.damping,0,30))return refuse("damping",-1,0,30);
    if(!between(s.lag,0,3))return refuse("lag",-1,0,3);
    if(!between(s.gravityScale,-10,10))return refuse("gravityScale",-1,-10,10);
    if(!between(s.inertia,0,10))return refuse("inertia",-1,0,10);
    if(!between(s.wind,0,10))return refuse("wind",-1,0,10);
    if(!between(s.radius,0,.5f))return refuse("radius",-1,0,.5f);
    if(!between(s.cohesion,0,1))return refuse("cohesion",-1,0,1);
    if(!between(s.delay,0,.5f))return refuse("delay",-1,0,.5f);
    if(!between(s.drag,0,10))return refuse("drag",-1,0,10);
    if(!between(s.angular,0,10))return refuse("angular",-1,0,10);
    if(!between(s.maxSlope,.01f,4))return refuse("maxSlope",-1,.01f,4);
    if(!between(s.lift,-4,4))return refuse("lift",-1,-4,4);
    auto a=s.axisResponse;
    if(!between(a.x,0,32)||!between(a.y,0,32)||!between(a.z,0,32))return refuse("axisResponse",-1,0,32);
    if(!between(s.damping,1,30))return {Verdict::warning,"damping",-1,1,30};
    if(!between(s.bendStiffness,2,32))return {Verdict::warning,"bendStiffness",-1,2,32};
    if(!between(s.radius,0,.1f))return {Verdict::warning,"radius",-1,0,.1f};
    if(!between(s.gravityScale,-3,3))return {Verdict::warning,"gravityScale",-1,-3,3};
    return {};
}

inline Check check(const Set& s) noexcept {
    using namespace detail;
    if(s.version!=MotionVersion)return refuse("version",-1,MotionVersion,MotionVersion);
    if(s.own<2||s.own>Own)return refuse("own",-1,2,Own);
    if(s.count<1||s.count>s.own/2)return refuse("count",-1,1,float(s.own/2));
    if(s.colliderCount<0||s.colliderCount>MaxColliders)return refuse("colliderCount",-1,0,MaxColliders);
    if(!s.parents)return refuse("parents");
    if(!s.bind)return refuse("bind");
    if(!s.strands)return refuse("strands");
    if(s.colliderCount&&!s.colliders)return refuse("colliders");
    unsigned char owner[Game+Own]{};
    for(int i=0;i<Game+s.own;++i){
        int p=s.parents[i];
        if(p<(i<Game?-1:0)||p>=i)return refuse("parents",i,i<Game?-1.f:0.f,float(i-1));
        if(!reasonable(s.bind[i]))return refuse("bind",i);
        if(!ok(model(s,i)))return refuse("bind",i);
        if(i>=Game&&s.rest&&(!reasonable(s.rest[i-Game])||!ok(model(s,i,true))))return refuse("rest",i);
    }
    Check result;
    for(int i=0;i<s.count;++i){
        const auto& t=s.strands[i];
        if(t.support < -1 || t.support>=s.colliderCount)return refuse("support",i,-1,float(s.colliderCount-1));
        if(!finite(t.outward.x)||!finite(t.outward.y)||!finite(t.outward.z))return refuse("outward",i);
        auto c=check(t.settings);
        if(c.verdict==Verdict::refused){c.index=i;return c;}
        if(c.verdict==Verdict::warning&&result.verdict==Verdict::ok){c.index=i;result=c;}
        if(t.rootJoint<Game||t.rootJoint>=Game+s.own)return refuse("rootJoint",i,Game,float(Game+s.own-1));
        if(t.tipJoint<=t.rootJoint||t.tipJoint>=Game+s.own)return refuse("tipJoint",i,float(t.rootJoint+1),float(Game+s.own-1));
        int n=t.tipJoint;
        for(;;){
            if(n<t.rootJoint)return refuse("rootJoint",i);
            if(owner[n])return refuse("overlap",i);
            owner[n]=static_cast<unsigned char>(i+1);
            if(n==t.rootJoint)break;
            int p=s.parents[n];
            if(!between(len(model(s,n).p-model(s,p).p),.000001f,10.f))return refuse("bind.length",n,.000001f,10);
            if(!between(len(model(s,n,true).p-model(s,p,true).p),.000001f,10.f))return refuse("rest.length",n,.000001f,10);
            n=p;
        }
    }
    for(int i=0;i<s.colliderCount;++i){
        const auto& c=s.colliders[i];
        bool used=false,optional=false;
        for(int k=0;k<s.count;++k){
            used|=(s.strands[k].colliderMask&(1u<<i))!=0;
            optional|=s.strands[k].support==i;
        }
        // A masked support is only a hint for the upright response frame.
        if(!used&&optional)continue;
        if(c.jointA>=Game+s.own)return refuse("jointA",i,0,float(Game+s.own-1));
        if(c.jointB>=Game+s.own)return refuse("jointB",i,0,float(Game+s.own-1));
        if(!valid(vec(c.a),100))return refuse("a",i,-100,100);
        if(!valid(vec(c.b),100))return refuse("b",i,-100,100);
        if(!between(c.radius,.01f,.50f))return refuse("colliders.radius",i,.01f,.50f);
    }
    for(int i=0;i<s.count;++i){
        auto ordered=[&](int j){for(;j>=Game;j=s.parents[j])if(owner[j]>i)return false;return true;};
        const auto& t=s.strands[i];
        if(!ordered(s.parents[t.rootJoint]))return refuse("strandOrder",i);
        for(int k=0;k<s.colliderCount;++k)if(t.colliderMask&(1u<<k)){
            const auto& c=s.colliders[k];
            if(!ordered(c.jointA)||!ordered(c.jointB))return refuse("colliderOrder",i);
        }
    }
    return result;
}
namespace detail {
struct Member {
    V bindAxis;
    Q material;
    int joint=0;
};
struct Attachment {
    Pose bind;
    V previous;
    int joint=0;
    unsigned mask=0;
    int support=-1;
    V outward{},bindTip;
};
struct Surface {
    Collider c;
    V localA,localB;
    float widthA=1,widthB=1;
};
struct State {
    Solver core;
    int own=0,shapes=0;
    bool fresh=true,pause=false,dynamic=false,dependent=false;
    double world[3]{},time=0;
    std::int16_t* parent=nullptr;
    Joint* fallback=nullptr;
    Member* member=nullptr;
    Attachment* anchor=nullptr;
    Surface* surface=nullptr;
    bool need[Game]{};
};
// Identical sizing and construction paths. Arrays are owned by the supplied
// block, whose address must remain stable until the instance is discarded.
struct Layout {
    unsigned char* base;
    std::size_t size=0;
    template<class T> T* take(int n) {
        size=(size+alignof(T)-1)&~(alignof(T)-1);
        std::size_t here=size;
        size+=sizeof(T)*n;
        if(!base||!n)return nullptr;
        return ::new(static_cast<void*>(base+here)) T[n]{};
    }
    State* build(const Set& s){
        State* a=take<State>(1);
        auto p=take<std::int16_t>(s.own+Game);
        auto j=take<Joint>(s.own);
        auto l=take<Solver::Link>(s.own);
        auto t=take<Solver::Line>(s.count);
        auto m=take<Member>(s.own);
        auto k=take<Attachment>(s.count);
        auto b=take<Surface>(s.colliderCount);
        if(a){
            a->own=s.own; a->shapes=s.colliderCount; a->fallback=j; a->parent=p;
            a->core.link=l; a->core.line=t; a->member=m; a->anchor=k; a->surface=b;
        }
        return a;
    }
};
// Transient arrays are disjoint from persistent state. Construct only the
// used extents even when the caller reuses a larger per-thread allocation.
struct Workspace {
    Pose* current;
    Frame* input;
    V* points;
    Capsule *body,*mapped;
    Workspace(Layout& a,int own,int count,int shapes)
        : current(a.take<Pose>(Game+own)), input(a.take<Frame>(count)),
          points(a.take<V>(own)), body(a.take<Capsule>(count*shapes)),
          mapped(a.take<Capsule>(shapes)) {}
};
inline V point(const Pose& a,V v){return a.p+rotate(a.q,mul(a.size,v));}
inline V localPoint(const Pose& a,V v){return div(a.q.local(v-a.p),a.size);}
inline float width(const Pose& a){return std::max(a.size.x,std::max(a.size.y,a.size.z));}

inline bool contacts(State& s,int i) {
    Capsule b[MaxColliders];
    int n=0,support=-1;
    auto& a=s.anchor[i];
    Capsule ref;
    if(a.support>=0) {
        auto& c=s.surface[a.support].c;
        ref={vec(c.a),vec(c.b),c.radius};
        if(c.jointA>=Game+s.own||c.jointB>=Game+s.own)ref.radius=0;
    }
    Solver::directions(s.core.line[i],a.outward,a.support>=0?&ref:nullptr,a.bindTip);
    for(int k=0;k<s.shapes;++k)if(a.mask&(1u<<k)){
        if(k==a.support)support=n;
        auto& c=s.surface[k].c;
        b[n++]={vec(c.a),vec(c.b),c.radius};
    }
    return s.core.contacts(i,b,n,support);
}

// Work in bind model axes. Parallel transport the existing displacement when
// a clip changes the rest pose; keep both interpolation endpoints coherent.
inline bool shape(State& s,int i,const Joint* joints,V* rest,const Settings* initial=nullptr) {
    auto& core=s.core;
    auto& l=core.line[i];
    Pose pose=s.anchor[i].bind;
    V root;
    V last{},prev{},nextPrev{},next{};
    for(int j=0;j<l.n;++j){
        auto& m=s.member[l.first+j];
        pose=compose(pose,joints[m.joint-Game]);
        if(!ok(pose))return false;
        if(!j)root=pose.p;
        rest[j]=pose.p-root;
        m.material=pose.q;
        if(!j)continue;
        auto& b=s.member[l.first+j-1];
        V d=rest[j]-rest[j-1];
        float length=len(d);
        if(!between(length,1.e-6f,10))return false;
        d=d*(1/length);
        Q swing=arc(b.bindAxis,d);
        b.material=inverse(swing)*b.material;
        if(j==l.n-1)m.material=inverse(swing)*m.material;
        if(initial)continue;
        auto& link=core.link[l.first+j];
        Q adjust=arc(link.axis,d);
        float ratio=length/link.length;
        next=next+rotate(adjust,link.pos-last)*ratio;
        nextPrev=nextPrev+rotate(adjust,link.prev-prev)*ratio;
        last=link.pos; prev=link.prev;
        link.prev=nextPrev;link.pos=next;link.length=length;
        link.axis=d;link.rest=rest[j];
        link.aim=rotate(adjust,link.aim);
        link.smoothed=rotate(adjust,link.smoothed);
    }
    if(initial){
        if(!core.add(root,rest,l.n,*initial))return false;
    } else l.root=root;
    return contacts(s,i);
}
} // namespace detail

inline std::size_t state_size(const Set& s) noexcept{
    if(s.own<2||s.own>Own||s.count<1||s.count>s.own/2||s.colliderCount<0||s.colliderCount>MaxColliders)return 0;
    detail::Layout layout{nullptr};layout.build(s);
    return (layout.size+state_alignment-1)&~(state_alignment-1);
}
inline std::size_t workspace_size(const Set& s) noexcept {
    if(!state_size(s))return 0;
    detail::Layout layout{nullptr};
    detail::Workspace work(layout,s.own,s.count,s.colliderCount);
    return (layout.size+state_alignment-1)&~(state_alignment-1);
}
inline Check configure(void* memory,std::size_t bytes,const Set& src) noexcept {
    using namespace detail;
    Check result=check(src);
    if(result.verdict==Verdict::refused)return result;
    if(!memory||reinterpret_cast<std::uintptr_t>(memory)%state_alignment||bytes<state_size(src))return refuse("state");
    Layout layout{static_cast<unsigned char*>(memory)};
    auto& s=*layout.build(src);
    std::copy_n(src.parents,Game+src.own,s.parent);
    std::copy_n(src.rest?src.rest:src.bind+Game,src.own,s.fallback);
    V rest[Own];
    auto mark=[&](int j){
        if(j>=Game)s.dependent=true;
        for(;j>=0;j=s.parent[j])if(j<Game)s.need[j]=true;
    };
    unsigned used=0;
    for(int i=0;i<src.count;++i)used|=src.strands[i].colliderMask;
    for(int k=0;k<s.shapes;++k){
        auto& b=s.surface[k];
        b.c=src.colliders[k];
        if(!(used&(1u<<k)))continue;
        Pose ca=model(src,b.c.jointA),cb=model(src,b.c.jointB);
        b.localA=localPoint(ca,vec(b.c.a));b.localB=localPoint(cb,vec(b.c.b));
        b.widthA=width(ca);b.widthB=width(cb);
        // Any strand can touch a capsule carried by another strand.
        // Fit the reference at rest, keeping the bind-local offsets for animation.
        if(src.rest&&(b.c.jointA>=Game||b.c.jointB>=Game)){
            auto settle=[&](int j,V local,Vec& ref,float bindWidth){
                if(j<Game)return 1.f;
                Pose pose=model(src,j,true);
                V v=point(pose,local);
                ref={v.x,v.y,v.z};
                return width(pose)/bindWidth;
            };
            float x=settle(b.c.jointA,b.localA,b.c.a,b.widthA);
            float y=settle(b.c.jointB,b.localB,b.c.b,b.widthB);
            // Scale both divisors equally to preserve the live/bind mean
            // even when the two ends change width by different amounts.
            float scale=.5f*(x+y);
            b.c.radius*=scale;
            b.widthA*=scale;b.widthB*=scale;
        }
        mark(b.c.jointA);mark(b.c.jointB);
    }
    for(int i=0;i<src.count;++i){
        const auto& t=src.strands[i];
        int p=s.parent[t.rootJoint];
        // Static sag is already in the carrier's rest pose. Measure motion from there.
        auto& a=s.anchor[i];a.joint=p;a.bind=model(src,p,true);a.mask=t.colliderMask;
        a.support=t.support;a.outward=vec(t.outward);
        // Measure the side of a moving support with the tip in the same
        // reference pose. A cooked outward direction still takes priority.
        bool settled=false;
        if(t.support>=0&&(used&(1u<<t.support))){
            const auto& c=s.surface[t.support].c;
            settled=p>=Game||c.jointA>=Game||c.jointB>=Game;
        }
        a.bindTip=model(src,t.tipJoint,settled).p-model(src,t.rootJoint,settled).p;
        mark(p);
        auto& l=s.core.line[i];
        l.first=s.core.used;
        for(int j=t.tipJoint;;j=s.parent[j]){++l.n;if(j==t.rootJoint)break;}
        int joint=t.tipJoint;
        for(int j=l.n-1;j>=0;--j){
            auto& m=s.member[l.first+j];
            m.joint=joint;
            int parent=s.parent[joint];
            if(j){
                V d=model(src,joint).p-model(src,parent).p;
                s.member[l.first+j-1].bindAxis=d*(1/len(d));
            }
            joint=parent;
        }
        if(!shape(s,i,s.fallback,rest,&t.settings))return refuse("rest",i);
    }
    s.core.bind();
    return result;
}
inline void start_from_rest(void* state) noexcept {
    if(!state)return;
    auto& s=*static_cast<detail::State*>(state);
    s.fresh=true;s.time=0;
    for(int j=0;j<s.core.used;++j)s.core.link[j].impulse={};
}
inline bool settings(const void* state,int i,Settings& out) noexcept {
    auto* s=static_cast<const detail::State*>(state);
    if(!s||i<0||i>=s->core.count)return false;
    out=s->core.line[i].tune;return true;
}
inline Check set(void* state,int i,const Settings& value) noexcept {
    auto* s=static_cast<detail::State*>(state);
    if(!s||i<0||i>=s->core.count)return detail::refuse("strand",i);
    auto c=check(value);
    if(c.verdict!=Verdict::ok)c.index=i;
    if(c.verdict!=Verdict::refused){
        s->core.tune(i,value);
        detail::contacts(*s,i);
    }
    return c;
}
inline bool push(void* state,int joint,Vec impulse) noexcept {
    using namespace detail;
    auto* s=static_cast<State*>(state);
    if(!s||!valid(vec(impulse),1000))return false;
    bool found=false;
    for(int i=0;i<s->core.count;++i){
        auto& l=s->core.line[i];
        for(int j=0;j<l.n;++j){
            if(joint==-1?!j:s->member[l.first+j].joint!=joint)continue;
            auto& p=s->core.link[l.first+std::max(1,j)];
            p.impulse=p.impulse+vec(impulse);
            if(dot(p.impulse,p.impulse)>1.e6f)p.impulse=p.impulse*(1000/len(p.impulse));
            found=true;
        }
    }
    return found;
}
inline void hold(void* state,bool pause) noexcept{if(state)static_cast<detail::State*>(state)->pause=pause;}
inline bool held(const void* state) noexcept{return state&&static_cast<const detail::State*>(state)->pause;}
namespace detail {
inline V breeze(V air,double clock,V origin,int index) {
    float speed=len(air);
    if(speed<1.e-6f)return {};
    V dir=air*(1/speed);
    double stamp=clock-.6*std::fmod((index%64)*.6180339887498949,1.)-
        .125*(origin.x*dir.x+origin.z*dir.z)-.1*(origin.x*dir.z-origin.z*dir.x);
    double t=stamp*6.283185307179586;
    float gust=float(std::cos(t/5.87214)+std::cos(t/2.32711)+std::cos(t/.94484));
    return air*(.03f*(1+gust*(2.5f/12)));
}
inline bool advance(State& s,const Input& in,Joint* out,void* workspace){
    Layout layout{static_cast<unsigned char*>(workspace)};
    Workspace w(layout,s.own,s.core.count,s.shapes);
    auto& core=s.core;
    const auto* rest=in.rest?in.rest:s.fallback;
    const auto& world=in.world;
    if(!in.game||!finite(in.seconds)||in.seconds<0||!valid(quat(world.turn))||
       !scale_ok(vec(world.size))||!valid(vec(in.wind),500))return false;
    for(int i=0;i<3;++i)if(!finite(world.place[i])||std::abs(world.place[i])>1.e15)return false;
    if(in.rest)for(int j=0;j<s.own;++j)if(!reasonable(rest[j]))return false;
    if(in.rest||s.dynamic){
        s.dynamic=true;
        for(int i=0;i<core.count;++i)if(!shape(s,i,rest,w.points))return false;
        s.dynamic=in.rest!=nullptr;
    }
    Pose* current=w.current;
    Pose base{unit(quat(world.turn)),{},vec(world.size)};
    for(int j=0;j<Game;++j){
        if(!s.need[j])continue;
        if(!reasonable(in.game[j]))return false;
        int p=s.parent[j];
        current[j]=compose(p<0?base:current[p],in.game[j]);
        if(!ok(current[j]))return false;
    }
    V translation{float(world.place[0]-s.world[0]),float(world.place[1]-s.world[1]),float(world.place[2]-s.world[2])};
    bool reset=s.fresh||in.seconds>1||len(translation)>.35+100*in.seconds;
    if(reset)translation={};
    std::copy_n(world.place,3,s.world);
    std::copy_n(rest,s.own,out);
    if(!s.pause)s.time+=std::min(in.seconds,.125);
    Frame* input=w.input;
    V* pts=w.points;
    // Coordinate transforms are shared between strands on the same
    // carrier. Compact by mask only after each point has been transformed.
    Capsule* mapped=w.mapped;
    unsigned ready=0;
    int reference=-1;
    double carry=core.remainder;
    // Disjoint branches share a pass. For a dependent branch, compose the
    // solved carrier first. Each group consumes the same time interval.
    for(int first=0;first<core.count;){
        int end=s.dependent?first+1:core.count;
        if(s.dependent)for(int j=Game;j<Game+s.own;++j){
            current[j]=compose(current[s.parent[j]],out[j-Game]);
            if(!ok(current[j]))return false;
        }
        for(int i=first;i<end;++i){
            auto& a=s.anchor[i];auto& l=core.line[i];auto& f=input[i];
            const auto& anchor=current[a.joint];
            f.turn=unit(anchor.q*inverse(a.bind.q));
            V scale=div(anchor.size,a.bind.size);
            V origin=point(anchor,localPoint(a.bind,l.root));
            f.delta=reset?V{}:translation+(origin-a.previous);
            a.previous=origin;
            f.air=breeze(vec(in.wind),s.time,origin,i);
            if(reference!=a.joint||s.dependent){reference=a.joint; ready=0;}
            if(i>first&&s.anchor[i-1].joint==a.joint&&s.anchor[i-1].mask==a.mask){
                l.body=core.line[i-1].body;
                continue;
            }
            int n=0;
            Capsule* body=s.shapes?w.body+i*s.shapes:nullptr;
            auto map=[&](int joint,V local) {
                return a.bind.p+rotate(a.bind.q,div(anchor.q.local(point(current[joint],local)-anchor.p),scale));
            };
            for(int k=0;k<s.shapes;++k)if(a.mask&(1u<<k)){
                if(ready&(1u<<k)){body[n++]=mapped[k];continue;}
                const auto& b=s.surface[k];int x=b.c.jointA,y=b.c.jointB;
                float ax=in.thickness&&x<Game?in.thickness[x]:1.f;
                float ay=in.thickness&&y<Game?in.thickness[y]:1.f;
                if(!between(ax,0,10)||!between(ay,0,10))return false;
                float radius=b.c.radius*.5f*(ax*width(current[x])/b.widthA+ay*width(current[y])/b.widthB)*
                    width(a.bind)/width(anchor);
                mapped[k]={map(x,b.localA),map(y,b.localB),radius};
                ready|=1u<<k;
                body[n++]=mapped[k];
            }
            l.body=n?body:nullptr;
        }
        core.remainder=carry;
        if(reset){
            core.reset(input,first,end);
            if(!s.fresh)for(int i=first;i<end;++i){
                const auto& line=core.line[i];
                for(int j=0;j<line.n;++j)core.link[line.first+j].impulse={};
            }
        }
        if(s.pause){
            for(int i=first;i<end;++i){
                auto& l=core.line[i];
                l.input=l.last=input[i].turn;
                l.pending={};
            }
        }else if(!reset||s.fresh)core.step(in.seconds,input,first,end);
        core.points(pts,first,end);
        for(int i=first;i<end;++i){
            auto& l=core.line[i];
            l.body=nullptr;
            // A root pivots about its authored position. Preserve all local
            // places/scales. The incoming link sets each child's position.
            Q parent=s.anchor[i].bind.q;
            Q swing;
            for(int j=0;j<l.n;++j){
                int k=l.first+j;
                const auto& m=s.member[k];
                if(j+1<l.n){
                    V d=pts[k+1]-pts[k];
                    float length=len(d);
                    if(!finite(length)||length<1.e-8f)return false;
                    swing=arc(m.bindAxis,d*(1/length));
                }
                Q model=swing*m.material;
                Q local=unit(inverse(parent)*model);
                if(!valid(local))return false;
                auto* q=out[m.joint-Game].turn;
                q[0]=local.v.x;q[1]=local.v.y;q[2]=local.v.z;q[3]=local.w;
                parent=model;
            }
        }
        first=end;
    }
    s.fresh=false;
    return true;
}
} // namespace detail
inline bool step(void* state,const Input& in,Joint* out,void* workspace) noexcept {
    if(!state)return false;
    // Check signed zero and invalid time before any floating-point comparison.
    std::uint64_t bits;std::memcpy(&bits,&in.seconds,sizeof bits);
    volatile auto magnitude=bits&0x7fffffffffffffffULL;
    bool ready=workspace&&reinterpret_cast<std::uintptr_t>(workspace)%state_alignment==0;
    if(ready&&magnitude==0)return true;
    if(!out)return false;
    auto& s=*static_cast<detail::State*>(state);
    if(ready&&magnitude<0x7ff0000000000000ULL&&detail::advance(s,in,out,workspace))return true;
    for(int i=0;i<s.core.count;++i)s.core.line[i].body=nullptr;
    start_from_rest(state);
    std::copy_n(s.fallback,s.own,out);
    return false;
}
} // namespace kiln::strands::v1

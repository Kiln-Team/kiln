// SPDX-License-Identifier: MIT
// Guide dynamics in metres, Y up, +Z forward. One Solver per wearer and set. No game types.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include "strand_types.h"

namespace kiln::strands::v1::detail {
constexpr int Bones = Own, Lines = MaxStrands, Shapes = MaxColliders;
constexpr double Tick = 1.0 / 60;
struct V {
    float x=0, y=0, z=0;
    V operator+(V b) const { return {x+b.x,y+b.y,z+b.z}; }
    V operator-(V b) const { return {x-b.x,y-b.y,z-b.z}; }
    V operator*(float k) const { return {k*x,k*y,k*z}; }
};
inline float dot(V a,V b) {return a.x*b.x+a.y*b.y+a.z*b.z;}
inline V cross(V a,V b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
inline V mix(V a,V b,float f){return a+(b-a)*f;}
inline float len(V v){return std::sqrt(dot(v,v));}
inline V soft(V v,float k){return v*(k/std::sqrt(k*k+dot(v,v)));}
struct Q {
    V v{};
    float w=1;
    V local(V u) const {return u+cross(v,cross(v,u)-u*w)*2;}
};
inline float dot(Q a,Q b){return dot(a.v,b.v)+a.w*b.w;}
inline Q mix(Q a,Q b,float u){
    float v=dot(a,b)<0?-u:u;
    Q c{a.v*(1-u)+b.v*v,a.w*(1-u)+b.w*v};
    float s=1/std::sqrt(dot(c,c));
    return {c.v*s,c.w*s};
}
// Read the exponent as an integer. Force the bit test to survive even under
// Clang finite-math assumptions at the public input boundary.
inline bool finite(const float& v){
    std::uint32_t bits; std::memcpy(&bits,&v,sizeof bits);
    volatile auto raw=bits;
    return (raw&0x7f800000u)!=0x7f800000u;
}
inline bool finite(const double& v){
    std::uint64_t bits; std::memcpy(&bits,&v,sizeof bits);
    volatile auto raw=bits;
    return (raw&0x7ff0000000000000ULL)!=0x7ff0000000000000ULL;
}
inline bool valid(V a,float max=1e6f) {
    return finite(a.x)&&finite(a.y)&&finite(a.z)&&std::abs(a.x)<=max && std::abs(a.y)<=max && std::abs(a.z)<=max;
}
inline Q inverse(Q a){return {a.v*(-1),a.w};}
inline Q operator*(Q a,Q b){return {b.v*a.w+a.v*b.w+cross(a.v,b.v),a.w*b.w-dot(a.v,b.v)};}
inline Q unit(Q q){float k=1/std::sqrt(dot(q,q));return {q.v*k,q.w*k};}
inline V rotate(Q a,V v){return inverse(a).local(v);}
inline bool valid(Q q){return valid(q.v,2)&&finite(q.w)&&dot(q,q)>.25f && dot(q,q)<4;}
inline float at(Curve c,float u) {
    return u<.5f?c.root+(c.middle-c.root)*(2*u):c.middle+(c.tip-c.middle)*(2*u-1);
}
inline Q arc(V a,V b){
    float c=1+dot(a,b);
    if(c>1e-6f)return unit(Q{cross(a,b),c});
    V axis=std::abs(a.x)<.75f?V{1,0,0}:V{0,1,0};
    return unit(Q{cross(a,axis),0});
}
struct Capsule {V a,b; float radius=0;};
struct Frame {
    V delta; // world translation of anchor since previous input
    Q turn;
    V air;   // world m/s, already phased per line
};
// A capsule is reduced at bind time to a supporting plane at the closest
// point. Use the same side throughout a turn. Crossing its centre cannot
// swap a lock from the back to the chest. Planes move with the capsule.
struct Plane {
    V normal;
    float along=0,margin=0,bindRadius=0;
    int id=-1;
};
struct Solver {
    struct Link {
        V rest,axis;
        float length=0,omega=0,loss=0,gain=0;
        V tilt,rate,wave,prev,pos,travel,aim,smoothed;
        Plane plane[3];
        float follow=0,heave=0;
        int near[2]{-1,-1};
        float gravity=1,air=.5f,mass=1,cohesion=0,radius=0;
        V impulse;
    };
    Link* link=nullptr;
    struct Line {
        int first=0,n=0;
        V root;
        Settings tune;
        V velocity, filtered, pending, rotation;
        Q last;
        // Transverse response to a change of vertical momentum. Samples
        // move in material coordinates, including around a turn.
        float axial[32]{},speed=0;
        int cursor=0;
        int shapes=0;
        const Capsule* body=nullptr; // borrowed for step() only
        V radial,normal,bindCentre,across,inward;
        int support=-1;
        float angle=0,bias=0,slope=0,gate=0,extra=0;
        Q input;
    };
    Line* line=nullptr;
    int count=0,used=0;
    double remainder=0;

    // rest[] is anchor-relative. The first point is fixed, its outgoing link isn't.
    bool add(V root,const V* rest,int n,Settings s={}) {
        if(!rest || n<2 || n>Bones-used || !valid(root,1000) || !valid(rest[0]) || len(rest[0])>1e-5f )return false;
        Line &l=line[count];
        l.first=used; l.n=n; l.root=root; l.tune=s;
        for(int j=0;j<n;++j){
            Link &p=link[used+j];
            p.rest=p.prev=p.pos=rest[j];
            if(!j) continue;
            V d=rest[j]-rest[j-1];
            p.length=len(d);
            if(!(finite(p.length)&&p.length>=1e-6f && p.length<=10))return false;
            p.smoothed=p.aim=p.axis=d*(1/p.length);
        }
        directions(l,{},nullptr,rest[n-1]);
        tune(count,s);
        used+=n; ++count;
        return true;
    }
    void tune(int i,const Settings& s){
        Line& l=line[i];
        l.tune=s;
        for(int j=1;j<l.n;++j){
            Link& p=link[l.first+j];
            float u=float(j-1)/std::max(1,l.n-2);
            p.omega=at(s.bendStiffness,u);
            p.loss=at(s.damping,u);
            p.gain=at(s.lag,u);
            p.follow=1/(1+s.delay*60/std::max(1,l.n-2));
            p.gravity=at(s.gravityScale,u);
            p.air=at(s.wind,u);
            p.mass=at(s.inertia,u);
            p.cohesion=at(s.cohesion,u)*.5f;
            p.radius=at(s.radius,u);
        }
    }
    // Link to the two closest locks at the same fractional length. No order dependence.
    void bind(){
        for(int i=0;i<count;i++){
            Line& l=line[i];
            for(int j=1;j<l.n;j++){
                Link& p=link[l.first+j];
                float a=.115f,b=a;
                for(int k=0;k<count;k++)if(k!=i){
                    Line& r=line[k];
                    int u=r.first+std::max(1,int(.5f+j*float(r.n-1)/(l.n-1)));
                    float d=len(l.root+p.rest-r.root-link[u].rest);
                    if(d<a){b=a;p.near[1]=p.near[0];a=d;p.near[0]=u;}
                    else if(d<b){b=d;p.near[1]=u;}
                }
            }
        }
    }
    // Build a horizontal response frame from a cooked direction, the side
    // of a support, or the bind shape. The anchor carries the entire frame.
    static void directions(Line& l,V out,const Capsule* c,V relativeTip) {
        auto horizontal=[](V v){
            if(!finite(v.x)||!finite(v.z))return V{};
            float m=std::max(std::abs(v.x),std::abs(v.z));
            return m>0 ? V{v.x/m,0,v.z/m} : V{};
        };
        V d=horizontal(out);
        V tip=l.root+relativeTip;
        if(dot(d,d)==0&&c&&valid(c->a)&&valid(c->b)&&finite(c->radius)&&c->radius>0){
            V axis=c->b-c->a;
            float u=std::clamp(dot(tip-c->a,axis)/std::max(1.e-12f,dot(axis,axis)),0.f,1.f);
            d=horizontal(tip-mix(c->a,c->b,u));
        }
        if(dot(d,d)==0)d=horizontal(tip);
        if(dot(d,d)==0)d=horizontal(relativeTip);
        if(dot(d,d)==0)d={0,0,1};
        l.inward=d*(-1/len(d));
        l.across={l.inward.z,0,-l.inward.x};
    }
    void bindSupport(Line& l,const Capsule& c,int id){
        V axis=c.b-c.a;
        float span=len(axis);
        if(span<1.e-6f || c.radius<=0)return;
        axis=axis*(1/span);
        V rem=link[l.first+l.n-1].rest;
        V ortho=cross(axis,rem);
        float extent=len(ortho);
        if(extent<1.e-6f)return;
        ortho=ortho*(1/extent);
        l.bindCentre=mix(c.a,c.b,.5f);
        if(dot(ortho,l.root-l.bindCentre+rem)<0)ortho=ortho*(-1);
        l.support=id;
        l.radial=cross(ortho,axis);
        l.normal=ortho;
        if(dot(l.radial,rem)<0)l.radial=l.radial*(-1);
        l.angle=boundary(l,c);
    }
    // Shapes in anchor coordinates, same order at bind and in each frame.
    bool contacts(int i,const Capsule* bind,int n,int support=-1){
        if(i<0||i>=count||n<0||n>Shapes||(!bind&&n)||support < -1||support>=n)return false;
        for(int j=0;j<n;++j){
            const auto& c=bind[j];
            if(!valid(c.a)||!valid(c.b)||!finite(c.radius)||c.radius<0||c.radius>=10)return false;
        }
        Line &l=line[i];l.shapes=n;
        l.support=-1;
        if(support>=0)bindSupport(l,bind[support],support);
        for(int j=1;j<l.n;j++){
            Link &p=link[l.first+j];float best[3]={.095f,.095f,.095f};
            for(auto& plane:p.plane)plane={};
            for(int k=0;k<n;k++){
                auto& c=bind[k];
                V axis=c.b-c.a;
                V d=l.root+p.rest-c.a;
                float u=std::clamp(dot(d,axis)/std::max(1e-12f,dot(axis,axis)),0.f,1.f);
                V v=d-axis*u;
                float r=len(v),gap=r-c.radius-p.radius;
                if(r<1e-5f || gap>=best[2])continue;
                int m=2;
                while(m>0 && gap<best[m-1]){best[m]=best[m-1];p.plane[m]=p.plane[m-1];--m;}
                best[m]=gap;
                p.plane[m]={v*(1/r),u,std::min(r-.0002f,c.radius+p.radius),c.radius,k};
            }
        }
        return true;
    }
    static float boundary(const Line& l,const Capsule& c) {
        V centre=mix(c.a,c.b,.5f)-l.root;
        float a=dot(centre,l.radial), b=dot(centre,l.normal);
        float r=c.radius+l.tune.radius.tip;
        return std::atan2(b,a)+std::asin(std::clamp(r/std::sqrt(a*a+b*b+1.e-9f),0.f,.99f));
    }
    // Rotate on the sphere of link length onto the allowed side. Even a
    // temporarily unreachable plane may never lengthen a link.
    static V collide(V dir,V at,const Link& p,const Capsule* body) {
        for(auto& plane:p.plane) {
            if(plane.id<0)break;
            const Capsule& c=body[plane.id];
            V n=plane.normal;
            float h=plane.margin+(c.radius-plane.bindRadius)-dot(at-mix(c.a,c.b,plane.along),n);
            float old=dot(dir,n);
            if(old*p.length>=h)continue;
            V tangent=dir-n*old;
            float t2=dot(tangent,tangent);
            if(t2<1e-9f)continue;
            float next=std::min(h/p.length,.995f);
            dir=tangent*std::sqrt(std::max(0.f,1-next*next)/t2)+n*next;
        }
        return dir;
    }
    void reset(const Frame* in,int begin=0,int end=-1) {
        if(end<0)end=count;
        remainder=0;
        for(int i=begin;i<end;++i){
            auto& l=line[i];
            l.input=l.last=valid(in[i].turn)?unit(in[i].turn):Q{};
            l.velocity=l.filtered=l.pending=l.rotation={};
            l.speed=l.bias=l.slope=l.gate=l.extra=0;
            for(float& v:l.axial)v=0;
        }
        for(int i=line[begin].first;i<line[end-1].first+line[end-1].n;i++){
            auto& p=link[i];p.prev=p.pos=p.rest;p.tilt=p.rate=p.travel=p.wave={};p.aim=p.smoothed=p.axis;
        }
    }
    void tick(const Frame* in,float span,float fraction,int begin,int end){
        constexpr float h=float(Tick);
        for(int i=begin;i<end;++i){
            auto& l=line[i];auto& f=in[i];auto& t=l.tune;
            Q q=mix(l.input,f.turn,fraction);
            V v=(l.pending+f.delta*span)*60;
            l.pending={};
            V old=l.filtered;
            l.velocity=mix(l.velocity,v,.39f);
            l.filtered=mix(old,l.velocity,.39f);
            V a=q.local(old-l.filtered)*60;
            Q dq=inverse(l.last)*q;
            l.last=q;
            l.rotation=mix(l.rotation,dq.v*(dq.w<0?-120.f:120.f),.23f);
            V down{0,-1,0};
            V g=q.local(down)-down;
            V air=q.local(f.air);
            // Rest already contains static sag. Only the change of gravity
            // in the attachment's coordinates loads the material.
            V force=soft({dot(a,l.across)*t.axisResponse.x,a.y*t.axisResponse.y,
                          (dot(a,l.inward)-a.y*.37f)*t.axisResponse.z},68.f);
            force.z=force.z/std::sqrt(1+force.z*force.z/400);
            force=l.across*force.x+V{0,force.y,0}+l.inward*force.z;
            V spin=soft(cross(l.rotation,down*.6f-l.inward*.8f)*(-.074f*t.angular),.75f);
            V speed=q.local(l.filtered);
            l.speed+=.076f*(l.filtered.y-l.speed);
            float impulse=l.filtered.y-l.speed;
            l.cursor=(l.cursor+1)&31;
            l.axial[l.cursor]=impulse/std::sqrt(1+.64f*impulse*impulse);
            float delay=std::clamp(t.delay*60,0.f,30.f);
            for(int j=1;j<l.n;j++){
                Link& p=link[l.first+j];
                float w=p.omega;
                float u=float(j-1)/std::max(l.n-2,1);
                V drag=(air*p.air-speed)*(2.7f*t.drag);
                V drive=(force*p.mass+drag*(w*.1f)+(g*(.79f*p.gravity)+spin)*((.26f+.92f*u)*w*w))*p.gain;
                p.rate=p.rate+q.local(p.impulse)*(1/std::max(.05f,p.length));
                p.impulse={};
                p.rate=p.rate+(drive-p.tilt*(w*w)-p.rate*p.loss)*h;
                p.tilt=p.tilt+p.rate*h;
                if(dot(p.rate,p.rate)>16384.f)p.rate=p.rate*(128/len(p.rate));
                if(dot(p.tilt,p.tilt)>256.f)p.tilt=p.tilt*(16/len(p.tilt));
                V angle=soft(p.tilt,t.maxSlope);
                // A cascade of causal delays transports the proximal bend
                // outwards. The local response adds a slower free tip mode.
                p.travel=j==1 ? angle : mix(p.travel,link[l.first+j-1].travel,p.follow);
                p.travel=p.travel+(angle-p.travel)*.025f;
                V target=mix(p.travel*(1+.65f*u),angle,.20f+.10f*u);
                p.wave=mix(p.wave,target,.48f);
                // A pulse launched by the rapid rise/fall of the attachment
                // travels along the line. Interpolate the two bounding ticks.
                float at=delay*u;
                int offset=int(at);
                float front=l.axial[(l.cursor-offset)&31];
                float back=l.axial[(l.cursor-offset-1)&31];
                p.heave=(front+(back-front)*(at-offset))*t.lift*p.gain*(1.26f-1.49f*u+2.20f*u*u);
            }
        }
        for(int i=begin;i<end;i++){
            Line& l=line[i];
            V pos{},projected{};
            bool supported=l.body&&l.support>=0;
            float shallow=100.f;
            for(int j=1;j<l.n;j++){
                Link& p=link[l.first+j];
                V wave=p.wave;
                for(int k:p.near)if(k>=0)wave=wave+(link[k].wave-p.wave)*p.cohesion;
                wave=wave+l.inward*p.heave;
                V d=p.axis+wave-p.axis*dot(p.axis,wave);
                d=d*(1/len(d));
                if(l.body&&(!supported||j*2<l.n)){
                    V contact=collide(d,l.root+projected,p,l.body);
                    // A guide passing the moving shoulder must not reverse
                    // its tangent in one step even if constraints conflict.
                    d=d+soft(contact-d,.52f);
                    d=d*(1/len(d));
                }
                projected=projected+d*p.length;
                p.aim=mix(p.aim,d,.36f);
                p.smoothed=mix(p.smoothed,p.aim,.43f);
                V step=dot(p.smoothed,p.smoothed)>1.e-12f?p.smoothed*(p.length/len(p.smoothed)):p.axis*p.length;
                pos=pos+step;
                if(supported&&j*3>=l.n*2)shallow=std::min(shallow,dot(pos,l.normal)/std::max(1.e-5f,dot(pos,l.radial)));
                p.prev=p.pos; p.pos=pos;
            }
            if(supported) {
                float target=boundary(l,l.body[l.support]);
                float gap=target-std::atan(shallow);
                float movement=dot(l.filtered,l.filtered);
                float idle=1.f/(1+movement*2.f+dot(l.rotation,l.rotation)*.6f);
                gap-=std::max(0.f,l.angle-.16f)*idle;
                // The authored pose already contains static sag. An inflated
                // support must not move a motionless model in its bind pose.
                auto& shape=l.body[l.support];
                V shift=mix(shape.a,shape.b,.5f)-l.bindCentre;
                float active=std::min(1.f,dot(shift,shift)*1.e6f+movement*1.e4f+
                                           dot(l.rotation,l.rotation)*100.f);
                gap*=active;
                float wanted=std::clamp(gap*.63f,0.f,.82f);
                l.slope=.62f*l.slope+.044f*(wanted-l.bias);
                l.bias+=l.slope;
                float deep=std::max(gap-l.bias-.115f,0.f);
                l.extra=.58f*l.extra+.086f*(deep-l.gate);
                l.gate+=l.extra;
                float delta=l.bias+std::max(0.f,l.gate)*.73f;
                V old{},at{};
                for(int j=1;j<l.n;j++){
                    auto& p=link[l.first+j];
                    float u=float(j-1)/std::max(l.n-2,1);
                    float bell=4*u*(1-u);
                    float a=delta*(.34f+.82f*u+.342f*bell*bell);
                    V n=cross(l.radial,l.normal);
                    Q bend{n*std::sin(.5f*a),std::cos(.5f*a)};
                    at=at+rotate(bend,p.pos-old);
                    old=p.pos;
                    p.pos=at;
                }
            }
        }
    }
    void step(double dt,const Frame* in,int begin=0,int end=-1){
        if(end<0)end=count;
        if(dt==0||begin==end)return;
        if(!finite(dt)||!(dt>0 && dt<=1)){reset(in,begin,end);return;}
        for(int i=begin;i<end;i++){
            if(!valid(in[i].delta)||!valid(in[i].air,500)||!valid(in[i].turn)||
               len(in[i].delta)>.35f+100*dt){
                reset(in,begin,end);return;
            }
        }
        // A hitch must not queue an unbounded catch-up or synthesize
        // a huge throw from a full second of accumulated travel.
        double elapsed=dt;
        dt=std::min(dt,.125);
        remainder+=dt;
        float last=0;
        while(remainder+1e-10>=Tick){
            remainder=std::max(0.,remainder-Tick);
            float fraction=float(1-remainder/dt);
            tick(in,float((fraction-last)*dt/elapsed),fraction,begin,end);
            last=fraction;
        }
        for(int i=begin;i<end;i++){
            line[i].input=in[i].turn;
            line[i].pending=line[i].pending+in[i].delta*float((1-last)*dt/elapsed);
        }
    }
    // Rebuild interpolated links with the authored lengths at render rate.
    void points(V* dst,int begin=0,int end=-1)const{
        if(end<0)end=count;
        float u=float(remainder/Tick);
        for(int i=begin;i<end;i++){
            auto& l=line[i];
            V prev{},pos{};
            for(int j=0;j<l.n;j++){
                int k=l.first+j;
                auto& p=link[k];
                V x=mix(p.prev,p.pos,u);
                if(u==0)pos=p.prev;
                else if(j){
                    V d=x-prev;
                    float length=len(d);
                    pos=pos+(length>1e-8f?d*(p.length/length):p.axis*p.length);
                }
                dst[k]=pos;prev=x;
            }
        }
    }
};
} // namespace kiln::strands::v1::detail

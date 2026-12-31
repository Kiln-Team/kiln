// SPDX-License-Identifier: MIT
// Compile the real helpers and owner lifecycle against a fake engine; no game or Windows runtime needed.
#include "services/game_functions_core.h"
#include "services/limits_engine.h"
#include "../programs.cpp"
#include "../kiln_world_slots_internal.h"
#include "../writer_slots.h"
#include "../../items/world_program.h"
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <thread>
namespace kw {
int marks=0;
const KilnApi* g_api;
KilnOwner g_owner=1;
Layout L;
Features F;
std::atomic<uintptr_t> g_world{0};
std::atomic<uint64_t> g_internal_runs{0};
std::atomic<bool> g_world_live{false};
thread_local bool t_in_program=false;
std::string last_error;  // the KW_E lines since it was cleared (refusal reasons)
std::string last_info;   // the KW_I lines since it was cleared
void logf(int level,const char* format,...) {
    if (level!=KILN_LOG_ERROR && level!=KILN_LOG_INFO) return;
    char b[2048];
    va_list args;
    va_start(args,format);
    std::vsnprintf(b,sizeof b,format,args);
    va_end(args);
    (level==KILN_LOG_ERROR ? last_error : last_info)+=std::string(b)+"\n";
}
uint32_t fnv1a(std::string_view value,uint32_t hash) { for (unsigned char c:value) hash=(hash^c)*16777619u;return hash; }
uint32_t component_hash(std::string_view value) { return fnv1a(value); }
std::map<uint32_t,uint16_t> known_components;  // component hash -> the engine's type index
bool map_find_u16(uintptr_t,uint32_t key,uint16_t* value) {
    const auto at=known_components.find(key);
    if (at==known_components.end()) return false;
    if (value) *value=at->second;
    return true;
}
void teleport_in_program(KilnProgramCtx*) {}
bool game_in_slice() { return false; }  // wraps.cpp's: no wrap stage in this fixture
void map_each_u16(uintptr_t,const std::function<void(uint32_t,uint16_t)>&) {}  // entities.cpp's
uint32_t current_thread_id() { return 1; }
void writes_world_changing() {}  // tracked-write lifecycle belongs to writes_test; this fixture tests programs
void (*make_writer)() = nullptr;
void writes_before_world(uintptr_t) { if (make_writer) make_writer(); }
void writes_after_world() {}
uint32_t writes_capability() { return KILN_WORLD_CAP_TRACKED_WRITES; }
uint32_t ecs_capability() { return KILN_WORLD_CAP_ECS_READ; }
uint32_t named_capability() { return KILN_WORLD_CAP_NAMED_READ; }
std::vector<std::string> pruned_names;
bool seh_each(KilnProgramEachFn f,KilnProgramCtx* ctx,uint64_t* iter,KilnEntity e,void* user,unsigned long*) { f(ctx,iter,e,user);return true; }
bool seh_update(KilnProgramUpdateFn f,KilnProgramCtx* ctx,void* user,unsigned long*) { f(ctx,user);return true; }
// A fake engine table for register_into: count u16 at world + L.programs_count, entries from L.programs_table (the
// descriptor pointer at +0, the 1-based id at +L.entry_id), RegisterProgram refusing a full table as the engine does.
// `engine_skip` names a program the "engine" answers true for without registering it (descriptor flag 0x2 does that).
bool engine_on=false;
int engine_calls=0;
std::string engine_skip;
bool g_iter_begin_resolved=false;
std::unique_ptr<kiln::gate::GameFunctionsCore> g_gf;
void init_gf() {
    kiln::gate::functions::bind(nullptr);
    kiln::gate::GameFunctionsEnv env{};
    env.side=KILN_SIDE_SERVER;
    env.resolve_symbol=[](void*,std::string_view name,uintptr_t* out) -> bool {
        if (name=="world/IterBegin" && !g_iter_begin_resolved) return false;
        if (name=="gameplay/ProgramTime") return false;  // a build without it: program_emit refuses a GameEvent
        *out=0x2000;
        return true;
    };
    env.install_entry_hook=[](void*,uint32_t,uintptr_t,uint32_t,uint32_t,bool,KilnTypedFn,void*,KilnHandle* out) -> KilnResult {
        *out=1;
        return KILN_OK;
    };
    g_gf=std::make_unique<kiln::gate::GameFunctionsCore>(env);
    kiln::gate::functions::bind(g_gf->table());
    KilnHandle fh=0;
    g_gf->set_fake(
        kiln::gate::functions::world::registerProgram::kStableId,
        [](KilnCallFrame* frame,void*) -> KilnResult {
            if (!engine_on) return KILN_GF_ERR_FAULTED;
            ++engine_calls;
            const auto world=static_cast<uintptr_t>(frame->gpr[0]);
            const auto* d=reinterpret_cast<const EngineDesc*>(frame->gpr[1]);
            auto* count=reinterpret_cast<uint16_t*>(world+L.programs_count);
            if (std::string_view(d->name.s,d->name.n)==engine_skip) { frame->rax=1;return KILN_OK; }
            if (*count>=L.programs_max) { frame->rax=0;return KILN_OK; }
            const uintptr_t entry=world+L.programs_table+static_cast<uintptr_t>(*count)*L.programs_stride;
            std::memcpy(reinterpret_cast<void*>(entry),&d,8);
            const uint16_t id=static_cast<uint16_t>(*count+1);
            std::memcpy(reinterpret_cast<void*>(entry+L.entry_id),&id,2);
            ++*count;
            frame->rax=1;
            return KILN_OK;
        },
        nullptr,&fh);
}
bool seh_call(void (*f)(void*),void* c,unsigned long*) { f(c);return true; }
bool seh_read_u64(uintptr_t address,uint64_t* value) { std::memcpy(value,reinterpret_cast<void*>(address),8);return true; }
bool seh_copy(void* to,const void* from,size_t size) { std::memcpy(to,from,size);return true; }
StopDrain world_stop_drain(uint32_t, uint32_t) { return StopDrain{false, "a bounded wait only (test)"}; }
}
using namespace kw;
int main() {
    int checks=0,failures=0;
    auto check=[&](bool ok,const char* message) {++checks;if (!ok) {++failures;std::fprintf(stderr,"FAIL %s\n",message);} };
    KilnApi api{};
    api.on_tick_thread=[] {return true;};
    api.post=[](KilnOwner owner,KilnTaskFn,void*) -> KilnResult {return owner==99?KILN_ERR_REVOKED:KILN_OK;};
    g_api=&api;
    init_gf();
    F.programs=F.queue=F.write=F.read_other=true;
    Program program;
    program.slot=0;program.owner=99;program.reserved_mod="writer";program.reserved_key="pulse";
    program.state=KILN_PROGRAM_FAULTED;program.each=[](KilnProgramCtx*,uint64_t*,KilnEntity,void*) {};
    program.user=reinterpret_cast<void*>(1234);
    g_programs.push_back(&program);slot_bind_for_test(0,&program);
    static int posts=0;
    api.post=[](KilnOwner owner,KilnTaskFn,void*) -> KilnResult {++posts;return owner==99?KILN_ERR_REVOKED:KILN_OK;};
    programs_reap_owners();
    check(program.owner==g_owner && program.user==nullptr,"faulted reserved callback releases revoked owner");
    program.owner=55;posts=0;
    for (int i=0;i<100;++i) programs_reap_owners();
    check(posts==0,"owner liveness is probed at most once per second, not per tick");
    program.owner=g_owner;
    KilnHandle rebound=0;
    check(bind_program(100,kstr("writer"),kstr("pulse"),program.each,nullptr,&rebound)==KILN_OK && rebound==1,"faulted declaration rebinds after owner revocation");

    uint8_t job[32]{};
    void* buffer=reinterpret_cast<void*>(1234);
    std::memcpy(job,&buffer,sizeof buffer);
    ProgramCtx context{job,0,0},foreign{job,0,0};
    auto* good=reinterpret_cast<KilnProgramCtx*>(&context);
    auto* wrong=reinterpret_cast<KilnProgramCtx*>(&foreign);
    uint64_t iter[16]{};
    t_in_program=true;t_prog=&program;t_context=&context;t_iterator=iter;
    program.iter_size=sizeof iter;
    L.job_cmdbuf=L.job_storage=0;
    check(iter_begin(good,iter,sizeof iter)==KILN_ERR_UNAVAILABLE,"missing iterator symbol fails soft");
    check(iter_begin(wrong,iter,sizeof iter)==KILN_ERR_INVALID_ARGUMENT,"iterator initialization rejects a foreign context");
    namespace gf=kiln::gate::functions;
    auto f_next=gf::world::iterNext::set_fake([](void*,void*,uint32_t) -> bool { return true; });
    auto f_cur=gf::world::currentEntityId::set_fake([](void*,void* out) -> void* { *static_cast<uint32_t*>(out)=42; return out; });
    check(!iter_next(wrong,iter,sizeof iter),"iteration rejects a foreign context on the same worker");
    check(!iter_next(good,iter,8),"iteration rejects a buffer smaller than the engine layout");
    check(!iter_next(good,iter+1,sizeof iter),"iteration rejects an uninitialized iterator");
    check(iter_next(good,iter,sizeof iter),"matching iterator still advances");
    check(current_entity(wrong)==0 && current_entity(good)==42,"entity lookup uses this callback context only");
    check(command_buffer(wrong)==nullptr && command_buffer(good)==buffer,"command buffer uses this callback context only");
    {
        auto f_ro=gf::world::readOther::set_fake([](void* out,void*,uint64_t,uint32_t) -> void* {
            auto* s=static_cast<Slice*>(out);
            s->ptr=reinterpret_cast<void*>(1234);s->size=4;
            return out;
        });
        iter[1]=17;program.lists[L_OREAD].slot={1};
        uint32_t size=123;
        check(read_other(wrong,17,1,&size)==nullptr && size==0,"other read rejects a foreign context");
        check(read_other(good,18,1,&size)==nullptr && size==0,"other read rejects an undeclared accessor");
        check(read_other(good,17,1,&size)==buffer && size==4,"declared other read still succeeds");
    }
    {
        uint32_t size=123;
        auto f_ro_big=gf::world::readOther::set_fake([](void* out,void*,uint64_t,uint32_t) -> void* {
            auto* s=static_cast<Slice*>(out);
            s->ptr=reinterpret_cast<void*>(1234);s->size=uint64_t{UINT32_MAX}+1;
            return out;
        });
        check(read_other(good,17,1,&size)==nullptr && size==0,"component sizes cannot truncate at the ABI boundary");
    }
    program.lists[L_WRITE].slot={2};
    iter[7]=1;
    auto f_mark=gf::world::markWritten::set_fake([](void*,void*,void*,void*,uint16_t,uint8_t) { ++marks; });
    // With an invalid pointer these checks become an ASan crash unless validation happens before dereferencing it.
    mark_written(wrong,reinterpret_cast<uint64_t*>(1));
    mark_written(good,reinterpret_cast<uint64_t*>(1));
    check(marks==0,"mark_written rejects foreign/undeclared write records before reading them");
    mark_written(good,iter+2);
    check(marks==1,"declared write record still marks replication/save dirtiness");
    {
        // The Gate's programSlots counts a declared write whatever MarkWritten answers, as before the gf-perf wave
        // (world.write needs MarkWritten, so it is resolved whenever mark_written gets that far).
        auto f_refuse=gf::world::markWritten::set_fake(
            [](void*,void*,void*,void*,uint16_t,uint8_t) -> KilnResult { return KILN_ERR_UNAVAILABLE; });
        const uint64_t writes0=program.slot_writes.load();
        mark_written(good,iter+2);
        check(program.slot_writes.load()==writes0+1 && marks==1,"a refused MarkWritten still counts the declared slot write");
    }
    {
        // program_emit's answers as they were with the up-front is_resolved checks: a function the build has that
        // fails is INTERNAL, faulted or not; a GameEvent on a build without ProgramTime is UNAVAILABLE.
        static KilnTypesApi types{};
        types.header={sizeof(KilnTypesApi),KILN_TYPES_VERSION};
        types.type_by_name=[](KilnStr n) -> const KilnType* {
            const std::string_view name(n.ptr,n.len);
            return name=="HitEvent" || name=="GameEvent" ? reinterpret_cast<const KilnType*>(uintptr_t{16}) : nullptr;
        };
        types.type_info=[](const KilnType*,KilnTypeInfo* out) -> KilnResult {
            out->type_size=16;
            out->name=kstr("HitEvent");
            out->inner=nullptr;
            return KILN_OK;
        };
        api.service=[](KilnStr n,uint32_t) -> const void* {
            return std::string_view(n.ptr,n.len)==KILN_TYPES_SERVICE ? &types : nullptr;
        };
        program.lists[L_EOUT].names={"HitEvent","GameEvent"};
        program.lists[L_EOUT].slot={3,4};
        uint8_t ev[16]{};
        static KilnResult buf_rc=KILN_ERR_UNAVAILABLE;
        auto f_buf=gf::gameplay::jobEventBuffer::set_fake(
            [](void*) -> gf::CallResult<void*> { return {buf_rc,nullptr}; });
        check(program_emit(good,kstr("HitEvent"),ev,16)==KILN_ERR_INTERNAL,
              "program_emit: a resolved JobEventBuffer that refuses (not a fault) is INTERNAL");
        buf_rc=KILN_GF_ERR_FAULTED;
        check(program_emit(good,kstr("HitEvent"),ev,16)==KILN_ERR_INTERNAL,"program_emit: a faulted JobEventBuffer is INTERNAL");
        check(program_emit(good,kstr("HitEvent"),ev,8)==KILN_ERR_INVALID_ARGUMENT,
              "program_emit: a size that is not the event's, with the functions there, is INVALID_ARGUMENT");
        types.type_info=[](const KilnType*,KilnTypeInfo* out) -> KilnResult {
            out->type_size=16;
            out->name=kstr("GameEvent");
            out->inner=nullptr;
            return KILN_OK;
        };
        buf_rc=KILN_OK;
        check(program_emit(good,kstr("GameEvent"),ev,16)==KILN_ERR_UNAVAILABLE,
              "program_emit: a GameEvent on a build without ProgramTime is UNAVAILABLE, nothing emitted");
        program.lists[L_EOUT]={};
        api.service=nullptr;
    }
    {
        auto& feed = entity_changes::log();
        feed.start();
        uint64_t epoch = 0, cursor = 0;
        uint32_t n = 0;
        KilnWorldEntityChange changes[4]{};
        KilnResult qp_rc=KILN_ERR_UNAVAILABLE;
        bool full = false;
        auto f_qp=gf::world::queuePush::set_fake(
            [&](void*,void*,uint8_t,uint32_t,uint32_t) -> gf::CallResult<void*> {
                return {qp_rc, qp_rc==KILN_OK && !full ? buffer : nullptr};
            });
        L.cmdbuf_queue=0;
        g_queue_broken.store(false);
        check(queue_push(good,3,16,1)==nullptr && !g_queue_broken.load(),
              "queue_push does not latch g_queue_broken on non-fault errors");
        qp_rc=KILN_OK;
        check(queue_push(good,3,16,1)==buffer && !g_queue_broken.load(),
              "queue_push still succeeds after a non-fault unavailable error");
        check(feed.read(&epoch, &cursor, nullptr, 0, &n) == KILN_WORLD_CHANGES_RESYNC && cursor == 0,
              "nothing recorded while no service reads the feed");
        full = true;
        check(!queue_push(good,3,16,2), "full command queue refuses a component add");
        full = false;
        check(queue_push(good,3,16,3)==buffer, "one successful component add");
        check(feed.read(&epoch, &cursor, changes, 4, &n) == KILN_WORLD_CHANGES_OK && n == 1 &&
              changes[0].entity == 3 && changes[0].kind == KILN_WORLD_CHANGE_COMPONENT_ADDED,
              "only successful command pushes reach the feed");
        feed.invalidate();
        const auto old_cursor = cursor;
        queue_push(good,3,16,4);
        check(feed.read(&epoch, &cursor, changes, 4, &n) == KILN_WORLD_CHANGES_RESYNC && cursor == old_cursor,
              "world reset pauses writes until a reader takes a new snapshot");
        feed.stop();
        qp_rc=KILN_GF_ERR_FAULTED;
        check(queue_push(good,3,16,1)==nullptr && g_queue_broken.load(),
              "queue_push latches g_queue_broken on KILN_GF_ERR_FAULTED");
        g_queue_broken.store(false);
    }
    bool foreign_worker_rejected=false;
    std::thread worker([&] {foreign_worker_rejected=current_entity(good)==0 && command_buffer(good)==nullptr &&
        !iter_next(good,iter,sizeof iter);});
    worker.join();
    check(foreign_worker_rejected,"context cannot be reused on a different worker thread");
    t_in_program=false;t_prog=nullptr;t_context=nullptr;t_iterator=nullptr;
    check(current_entity(good)==0 && command_buffer(good)==nullptr,"helpers reject a context after callback return");
    g_programs.clear();slot_bind_for_test(0,nullptr);

    // The write program is registered without the names the world does not know; every other program is refused whole.
    check((program_capabilities()&KILN_WORLD_CAP_TRACKED_WRITES)!=0,"the capability word carries tracked writes");
    check((program_capabilities()&KILN_WORLD_CAP_NAMED_READ)!=0,"the capability word carries the named services");
    check((program_capabilities()&KILN_INTERNAL_WORLD_CAP_WORLD_SLOTS_33X)!=0,"the capability word carries the world-slots bit");
    // 33.x: Kiln-internal (kiln_world_slots_internal.h); 1.0 makes them public as KILN_PROGRAM_WORLD_SLOTS and
    // KILN_WORLD_CAP_WORLD_SLOTS with these very values
    static_assert(KILN_INTERNAL_PROGRAM_WORLD_SLOTS_33X==0x10000u && KILN_INTERNAL_WORLD_CAP_WORLD_SLOTS_33X==(1u<<8),
                  "1.0's public values: never renumber them");
    static_assert((KILN_INTERNAL_PROGRAM_WORLD_SLOTS_33X&0x5e1du)==0,
                  "no bit the game's own program descriptors use (sigdb/programs: 0x5e1d)");
    static_assert((KILN_INTERNAL_WORLD_CAP_WORLD_SLOTS_33X&(KILN_WORLD_CAP_WRITE_OTHER|KILN_WORLD_CAP_MULTI_EVENTS|
                    KILN_WORLD_CAP_BIND_PROGRAM|KILN_WORLD_CAP_TRACKED_WRITES|KILN_WORLD_CAP_ECS_READ|KILN_WORLD_CAP_ECS_WRITE|
                    KILN_WORLD_CAP_NAMED_READ|KILN_WORLD_CAP_NAMED_WRITE))==0,"no public capability's bit");
    static uintptr_t fake_world[4]{};
    static uintptr_t fake_registry[64]{};
    fake_world[0]=reinterpret_cast<uintptr_t>(fake_registry);
    L.world_storage=0;L.reg_components=8;L.reg_templates=16;
    g_registered_once=false;
    const KilnStr other[]={kstr("Health"),kstr("NoSuchComponent"),kstr("Fuel"),kstr("AlsoMissing")};
    KilnProgramDesc declared{};
    declared.size=sizeof declared;declared.flags=KILN_PROGRAM_SYSTEM|KILN_PROGRAM_HOST_ONLY;declared.name=kstr("kiln_test_writes");
    declared.update=[](KilnProgramCtx*,void*) {};
    declared.other_write=KilnNames{other,4,0};
    KilnHandle writes=0;
    check(register_program(g_owner,&declared,&writes,false)==KILN_OK && writes==1,"a program with four other-write names is accepted");
    program_set_prune(writes,[](std::string_view name) {pruned_names.emplace_back(name);});
    known_components={{fnv1a("Health",fnv1a("keen::ecs::")),20},{fnv1a("Fuel",fnv1a("keen::ecs::")),10}};
    Program* made=g_programs[0];
    prune_unknown(*made,reinterpret_cast<uintptr_t>(fake_world));
    check(pruned_names==std::vector<std::string>({"NoSuchComponent","AlsoMissing"}),"the names the world lacks are reported");
    check(made->lists[L_OWRITE].names==std::vector<std::string>({"Health","Fuel"}) && made->desc.other_write.n==2 &&
          made->desc.other_write.p==made->lists[L_OWRITE].refs.data(),"and leave the descriptor the engine will read");
    check(program_slot(writes,KILN_SLOT_OTHER_WRITE,kstr("Fuel"))==1 && program_slot(writes,KILN_SLOT_OTHER_WRITE,kstr("Health"))==2 &&
          program_slot(writes,KILN_SLOT_OTHER_WRITE,kstr("NoSuchComponent"))==-1 && made->O==2 && made->iter_size==24,
          "slots are laid out again for the names that stay (name order)");
    std::string why;
    check(validate(*made,reinterpret_cast<uintptr_t>(fake_world),why),"what is left validates against the world's maps");
    pruned_names.clear();
    prune_unknown(*made,reinterpret_cast<uintptr_t>(fake_world));
    check(pruned_names.empty() && made->desc.other_write.n==2,"a second world prunes nothing more");
    g_programs.clear();slot_bind_for_test(0,nullptr);
    delete made;  // the service never frees a program (the engine keeps its descriptor); the test has no engine

    // Kiln's growing callback bank (LIMITS.md row 13): starts at logical capacity 64 (clean game allocates zero
    // extra chunks) and grows on demand up to 896 on a dedicated server (1792 on a hosting client), preserving the
    // 8 built-in declaration slots and 1 late World.Write slot without double-counting them.
    g_registered_once=false;
    std::vector<KilnHandle> handles;
    auto sys=[](const std::string& name) {
        static std::vector<std::string> names;
        names.push_back(name);
        KilnProgramDesc d{};
        d.size=sizeof d;d.flags=KILN_PROGRAM_SYSTEM|KILN_PROGRAM_HOST_ONLY;d.name=kstr(names.back());
        d.each=[](KilnProgramCtx*,uint64_t*,KilnEntity,void*) {};
        return d;
    };
    int accepted=0;
    auto take=[&](const std::string& name) {
        KilnProgramDesc d=sys(name);
        KilnHandle h=0;
        const bool ok=register_program(g_owner,&d,&h,false)==KILN_OK && h==static_cast<KilnHandle>(accepted+1);
        if (ok) ++accepted,handles.push_back(h);
        return ok;
    };
    for (int i=0;i<63;++i) take("quota_"+std::to_string(i));
    check(accepted==63 && program_quota()==64 && g_slot_chunks[1].load()==nullptr,
          "63 programs fit inside baseline 64 with zero extra chunk allocations");
    check(program_ledger().taken==63 && program_ledger().kept==1,"the ledger tells the kept slot (kiln.world.budget: reserved)");
    // 64th and 65th direct callbacks grow the bank on demand (64 -> 128) while STILL keeping the late write slot!
    check(take("quota_63") && accepted==64 && program_quota()==128 && g_slot_chunks[1].load()!=nullptr && program_ledger().kept==1,
          "64th non-writer grows bank 64 -> 128 and keeps World.Write reserved");
    check(take("quota_64") && accepted==65 && program_quota()==128 && program_ledger().kept==1,
          "65th non-writer fits in the grown 128 bank");
    // Fill to 895 non-writers (dedicated server ceiling 896): 896th non-writer is refused so World.Write keeps slot 896.
    for (int i=65;i<895;++i) take("quota_"+std::to_string(i));
    check(accepted==895 && program_quota()==896 && program_ledger().kept==1,
          "895 non-writers grow the dedicated server bank to 896 with slot 896 still kept for World.Write");
    check(!take("quota_895") && programs_registered()==895 && t_refused.find("World.Write")!=std::string::npos,
          "896th non-writer is refused by name so World.Write keeps the last slot");
    check(take(kWriteProgramName) && accepted==896,"the write program gets the kept 896th slot of a full server bank");
    check(program_ledger().taken==896 && program_ledger().kept==0,"made, the write program holds its slot: nothing is kept");
    KilnProgramDesc over=sys("quota_896");
    KilnHandle oh=0;
    check(register_program(g_owner,&over,&oh,false)==KILN_ERR_UNAVAILABLE && oh==0,
          "the 897th on a server is refused (KILN_ERR_UNAVAILABLE), no handle");
    check(programs_registered()==896 && program_quota()==896,"the server ledger holds 896 of 896");
    check(slot_load(63)==g_programs[63] && g_programs[63]->desc.update==kTrampolines[63] &&
          slot_load(64)==g_programs[64] && g_programs[64]->desc.update==kTrampolines[64] &&
          slot_load(255)==g_programs[255] && g_programs[255]->desc.update==kTrampolines[255] &&
          slot_load(256)==g_programs[256] && g_programs[256]->desc.update==kTrampolines[256] &&
          slot_load(895)==g_programs[895] && g_programs[895]->desc.update==kTrampolines[895],
          "slots across chunk and 8-bit boundaries each own their exact trampoline");
    KilnProgramInfo info{};
    info.size=sizeof info;
    check(program_info(handles[895],&info)==KILN_OK && info.state==KILN_PROGRAM_PENDING,"the 896th is pending until a world registers it");

    // Once the server world registered its programs nothing is kept: a client-world program registered later may use the bank
    reset_program_bank_for_test();
    for (int i=0;i<895;++i) { KilnProgramDesc d=sys("early_"+std::to_string(i)); KilnHandle h=0; register_program(g_owner,&d,&h,false); }
    check(programs_registered()==895 && program_ledger().kept==1,"895 taken before the server world: the 896th is kept");
    g_registered_once=true;
    g_client_on=true;
    KilnProgramDesc after=sys("client_after");
    after.flags=KILN_PROGRAM_SYSTEM;
    KilnHandle ah=0;
    check(program_ledger().kept==0,"the server world registered without the write program: nothing is kept any more");
    check(register_program_world(g_owner,KILN_WORLD_CLIENT,&after,&ah)==KILN_OK && ah==896 && programs_registered()==896,
          "a client program registered after it succeeds in the hosting client bank");
    g_client_on=false;
    g_registered_once=false;

    // Mods' boot declarations: 55/56/57 grow cleanly (56 stays at 64, 57 grows to 128) and keep the last 8 at 896 (888/889)
    reset_program_bank_for_test();
    for (int i=0;i<55;++i) { KilnProgramDesc d=sys("svc_"+std::to_string(i)); KilnHandle h=0; register_program(g_owner,&d,&h,false); }
    KilnProgramDesc m1=sys("mod_a"),m2=sys("mod_b");
    KilnStr required[]={kstr("Fuel"),kstr("Health")}, optional[]={kstr("CurrentTransform")}, excluded[]={kstr("StaticTransform")};
    m1.flags=KILN_PROGRAM_EXCLUSIVE|KILN_PROGRAM_PINNED;
    m1.read={required,2,0}; m1.read_optional={optional,1,0}; m1.without={excluded,1,0};
    check(reserve_program("writer","a",&m1)==KILN_OK && programs_registered()==56 && program_quota()==64 && g_slot_chunks[1].load()==nullptr,
          "56th program (declaration) still fits in baseline 64 with 8 built-in headroom and zero extra chunks");
    check(reserve_program("writer","b",&m2)==KILN_OK && programs_registered()==57 && program_quota()==128 && g_slot_chunks[1].load()!=nullptr,
          "57th program (declaration) grows bank 64 -> 128 and succeeds instead of refusing at old 64 cap");
    uint32_t bytes=0;
    check(program_reservation(kstr("writer"),kstr("a"),nullptr,0,&bytes)==KILN_OK && bytes>0,"reservation query sizes the immutable boot snapshot");
    std::vector<char> snapshot(bytes+1);
    check(program_reservation(kstr("writer"),kstr("a"),snapshot.data(),bytes,&bytes)==KILN_OK,"reservation query copies its snapshot");
    const std::string saved(snapshot.data(),bytes);
    check(saved.find("flags=00000480\ninterval=1\n")!=std::string::npos,"snapshot preserves flags and scheduler interval");
    check(saved.find("read=Fuel,Health\nreadOptional=CurrentTransform\n")!=std::string::npos && saved.find("without=StaticTransform\n")!=std::string::npos,"snapshot retains ordered names, optional split and filter");
    required[0]=kstr("ChangedAfterBoot");
    g_programs[55]->desc.interval=9; // live descriptors are not the boot contract
    check(program_reservation(kstr("writer"),kstr("a"),snapshot.data(),bytes,&bytes)==KILN_OK && std::string(snapshot.data(),bytes)==saved,"snapshot survives changes to the live descriptor");
    check(program_reservation(kstr("other-mod"),kstr("a"),nullptr,0,&bytes)==KILN_ERR_NOT_FOUND && bytes==0,"reservation identity includes mod id");
    check(program_reservation(kstr("writer"),kstr("a"),snapshot.data(),1,&bytes)==KILN_ERR_BUFFER_TOO_SMALL,"short reservation buffer is refused");
    check(program_reservation(kstr("writer"),kstr("a"),nullptr,0,nullptr)==KILN_ERR_INVALID_ARGUMENT,"reservation query needs a size output");
    // Fill declarations up to 888 (leaving 8 for Kiln's own services at the real 896 table ceiling); 889th is refused.
    bool decl_ok=true;
    for (int i=57;i<888;++i) {
        KilnProgramDesc md=sys("mod_decl_"+std::to_string(i));
        decl_ok=decl_ok && reserve_program("writer","d"+std::to_string(i),&md)==KILN_OK;
    }
    KilnProgramDesc m889=sys("mod_decl_889");
    check(decl_ok && programs_registered()==888 && program_quota()==896,"declarations grow cleanly up to 888 of 896");
    check(reserve_program("writer","d889",&m889)==KILN_ERR_UNAVAILABLE && programs_registered()==888 &&
          t_refused.find("the last 8 of kiln.world's 896 program slots stay for Kiln's own services")!=std::string::npos,
          "889th declaration waits on the 8 kept for services at the real 896 ceiling: refused by name");
    int late=0;
    auto take_late=[&](const std::string& name) { KilnProgramDesc d=sys(name); KilnHandle h=0; late+=register_program(g_owner,&d,&h,false)==KILN_OK; };
    take_late(kWriteProgramName);  // made early, it takes its kept slot: nothing is kept any more
    for (int i=0;i<8;++i) take_late("late_"+std::to_string(i));
    check(late==8 && programs_registered()==896,"what registers later still finds its 8 (889..896), the write program among them");

    // A live engine table: 894 of 896 taken (the game's and another loader's). Kiln registers until the engine is full and
    // refuses the rest before calling the game; a program the engine "takes" without counting it is refused.
    reset_program_bank_for_test();
    static std::vector<uint8_t> engine(0x40+896*0x30);
    std::fill(engine.begin(),engine.end(),0);
    const uintptr_t world=reinterpret_cast<uintptr_t>(engine.data());
    L.programs_count=0;L.programs_table=0x40;L.programs_stride=0x30;L.programs_max=896;
    *reinterpret_cast<uint16_t*>(world)=894;
    engine_on=true;engine_calls=0;engine_skip="quota_b";
    for (const char* n : {"quota_a","quota_b","quota_c","quota_d"}) {
        KilnProgramDesc d=sys(n);
        KilnHandle h=0;
        register_program(g_owner,&d,&h,false);
    }
    known_components.clear();
    fake_world[0]=reinterpret_cast<uintptr_t>(fake_registry);
    register_into(world);
    auto state=[&](int i) { KilnProgramInfo x{};x.size=sizeof x;program_info(static_cast<KilnHandle>(i+1),&x);return x; };
    check(state(0).state==KILN_PROGRAM_ACTIVE && state(0).engine_id==895,"895 of 896: registered as #895");
    check(state(1).state==KILN_PROGRAM_REFUSED,"an engine that answers true without counting it: refused");
    check(state(2).state==KILN_PROGRAM_ACTIVE && state(2).engine_id==896,"896 of 896: registered as #896");
    check(state(3).state==KILN_PROGRAM_REFUSED && engine_calls==3,"the 897th is refused before the game is called");
    check(*reinterpret_cast<uint16_t*>(world)==896,"the engine table holds 896, no more");
    engine_on=false;
    reset_program_bank_for_test();

    // Both readers share one spare slot after declarations, loaders and the tracked writer. A later
    // hosted world reuses that handle, with its own event order.
    {
        static unsigned called=0;
        static KilnHandle writer=0, guard=0;
        static auto add=[](std::string_view name, KilnHandle* result) {
            KilnProgramDesc d{};
            d.size=sizeof d; d.name=kstr(name); d.flags=KILN_PROGRAM_SYSTEM|KILN_PROGRAM_HOST_ONLY;
            d.each=[](KilnProgramCtx*,uint64_t*,KilnEntity,void*) {};
            register_program(g_owner,&d,result,false);
        };
        static const KilnGuardReadersApi guards={{sizeof(KilnGuardReadersApi),1},[](bool hit,bool parry) {
            ++called;
            if (!hit || !parry) return;
            KilnStr events[]={kstr("HitEvent"),kstr("ParryEvent")};
            KilnProgramDesc d{};
            d.size=sizeof d; d.name=kstr("kiln_combat_blocks");
            d.flags=KILN_PROGRAM_SYSTEM|KILN_PROGRAM_HOST_ONLY|KILN_INTERNAL_PROGRAM_WORLD_SLOTS_33X;
            d.events_in={events,2,0};
            d.each=[](KilnProgramCtx*,uint64_t*,KilnEntity,void*) {};
            register_program(g_owner,&d,&guard,false);
        }};
        api.service=[](KilnStr name,uint32_t version) -> const void* {
            return sv(name)==KILN_GUARD_READERS_SERVICE && version==1 ? &guards : nullptr;
        };
        make_writer=[] { if (!writer) add(kWriteProgramName,&writer); };
        engine_on=true;
        L.world_storage=16; L.storage_kind=8; L.reg_events=24; F.events=true;
        for (unsigned early : {61u,62u,63u,893u,894u,895u}) {
            called=0; writer=guard=0;
            g_registered_once=false;
            for (unsigned i=0;i<early;++i) {
                KilnHandle h=0;
                add("existing_"+std::to_string(i),&h);
                check(h==i+1,"a program that fitted before guard events still fits");
            }
            for (unsigned pass=0;pass<2;++pass) {
                std::fill(engine.begin(),engine.end(),0);
                *reinterpret_cast<uintptr_t*>(world+L.world_storage)=reinterpret_cast<uintptr_t>(fake_registry);
                known_components[fnv1a("keen::ecs::HitEvent")]=pass ? 10 : 20;
                known_components[fnv1a("keen::ecs::ParryEvent")]=pass ? 20 : 10;
                on_world(world);
                check(called==1 && writer==early+1 && programs_registered()==std::min(early+2,896u),"writer first, one reader last, no repeat");
                check(guard==(early<895 ? early+2 : 0),"both queues fit in one spare slot or neither is admitted");
                check(state(early).state==KILN_PROGRAM_ACTIVE && state(early).engine_id==early+1,"the writer reaches the engine first");
                if (guard)
                    check(state(early+1).state==KILN_PROGRAM_ACTIVE &&
                          program_slot(guard,KILN_SLOT_EVENT_IN,kstr("HitEvent"))==(pass ? 1 : 2) &&
                          program_slot(guard,KILN_SLOT_EVENT_IN,kstr("ParryEvent"))==(pass ? 2 : 1),
                          "the shared guard inputs follow each world's type indices");
            }
            reset_program_bank_for_test();
        }
        api.service=nullptr; make_writer=nullptr; engine_on=false; g_world=0; g_registered_once=false;
        L.world_storage=0; L.storage_kind=-1; F.events=false; L.reg_events=-1; known_components.clear();
    }

    // kiln.world.budget's program_refusal (since 0.2.0-dev.33.34): why a mod's declaration has no running program
    {
        auto why=[](const char* mod,const char* key,uint32_t kind=KILN_WORLD_SERVER) {
            uint32_t n=0;
            if (program_refusal(kstr(mod),kstr(key),kind,nullptr,0,&n)!=KILN_OK) return std::string("-");
            std::string t(n,'\0');
            program_refusal(kstr(mod),kstr(key),kind,t.data(),n,&n);
            return t;
        };
        g_registered_once=false;
        KilnStr fuel[]={kstr("Fuel")};
        KilnProgramDesc bad=sys("mod_bad");
        bad.read={fuel,1,0};  // a SYSTEM program that asks for a component
        last_error.clear();
        check(reserve_boot_program("writer","bad",&bad,kWorldBitServer,kWorldBitServer)==KILN_ERR_INVALID_ARGUMENT &&
              why("writer","bad").find("a SYSTEM program iterates no entities")==0,"a declaration kiln.world does not accept: why");
        check(last_error.find("program 'writer/bad' refused: a SYSTEM program iterates no entities")!=std::string::npos &&
              last_error.find("mod_bad")==std::string::npos,"and its line names the mod and the key, not the engine's name");
        KilnProgramDesc held=sys("mod_full");
        check(reserve_boot_program("writer","full",&held,kWorldBitServer,kWorldBitServer)==KILN_OK && why("writer","full")=="-" &&
              why("writer","other")=="-" && why("other-mod","bad")=="-","a reserved program has no refusal; by mod and key");
        *reinterpret_cast<uint16_t*>(world)=896;
        engine_on=true;
        register_into(world);
        engine_on=false;
        KilnHandle h=0;
        check(bind_program(100,kstr("writer"),kstr("full"),held.each,nullptr,&h)==KILN_ERR_UNAVAILABLE &&
              why("writer","full")=="the world's program table is full (896/896)","refused by the world: unavailable, and why");
        check(last_error.find("program writer/full refused: the world's program table is full (896/896)")!=std::string::npos &&
              last_error.find("mod_full")==std::string::npos,"the world's refusal names it so too");
        check(reserve_boot_program("writer","full",&held,kWorldBitServer,kWorldBitServer)==KILN_ERR_INVALID_ARGUMENT &&
              why("writer","full").find("the name is taken")==0,"a name twice: why");
        // One side refused, the other not: each world's bind reads its own.
        note_refusal("writer","half",kWorldBitClient|kWorldBitPrediction,"a server mod has no client-world program");
        check(why("writer","half",KILN_WORLD_CLIENT)=="a server mod has no client-world program" &&
              why("writer","half",KILN_WORLD_PREDICTION)==why("writer","half",KILN_WORLD_CLIENT) && why("writer","half")=="-" &&
              why("writer","bad",KILN_WORLD_CLIENT)=="-","a refusal is one world's");
        note_refusal("broken-mod","",kWorldBitServer|kWorldBitClient|kWorldBitPrediction,"kiln.programs.json: unterminated manifest comment");
        uint32_t n=0;
        char one[1];
        check(why("broken-mod","any").find("unterminated manifest comment")!=std::string::npos && why("broken-mod","any",KILN_WORLD_CLIENT)==why("broken-mod","any") &&
              program_refusal(kstr("broken-mod"),kstr("any"),KILN_WORLD_SERVER,one,1,&n)==KILN_ERR_BUFFER_TOO_SMALL && n>1 &&
              program_refusal(kstr("broken-mod"),kstr("any"),KILN_WORLD_SERVER,nullptr,0,nullptr)==KILN_ERR_INVALID_ARGUMENT &&
              program_refusal(kstr("broken-mod"),kstr("any"),KILN_WORLD_KINDS,nullptr,0,&n)==KILN_ERR_INVALID_ARGUMENT,
              "a file that did not read refuses every key of the mod");
        // The engine skips it in one server world and takes it in the next: the first one's reason is over.
        reset_program_bank_for_test();
        KilnProgramDesc skipped=sys("mod_skipped");
        check(reserve_boot_program("writer","skipped",&skipped,kWorldBitServer,kWorldBitServer)==KILN_OK,"reserved");
        keep_refusal(*g_programs[0],"the engine skips it");
        const std::string first=why("writer","skipped");
        *reinterpret_cast<uint16_t*>(world)=10;
        engine_on=true;
        register_into(world);
        engine_on=false;
        check(first=="the engine skips it" && g_programs[0]->state.load()==KILN_PROGRAM_ACTIVE && why("writer","skipped")=="-",
              "a program that runs now has no refusal");
        reset_program_bank_for_test();
        KilnProgramDesc last=sys("mod_last");
        for (int i=0;i<888;++i) { KilnProgramDesc d=sys(i ? "fill_"+std::to_string(i) : std::string(kWriteProgramName)); KilnHandle f=0; register_program(g_owner,&d,&f,false); }
        check(reserve_boot_program("writer","last",&last,kWorldBitServer,kWorldBitServer)==KILN_ERR_UNAVAILABLE &&
              why("writer","last").find("program slots stay for Kiln's own services")!=std::string::npos,"no slot left at 888/896: why");
        reset_program_bank_for_test();
    }

    // "world" is part of a reservation's identity (0.2.0-dev.29, chapter 14): a declaration that is not the server
    // world's alone ends its boot snapshot with its world; a server one's text is what it was before
    g_registered_once=false;
    g_client_on=true;
    KilnStr names[]={kstr("RenderTransform")};
    auto entity=[&](const std::string& name,uint32_t flags) { KilnProgramDesc d=sys(name); d.flags=flags; d.read={names,1,0}; return d; };
    KilnProgramDesc ws=entity("w_server",KILN_PROGRAM_HOST_ONLY),wc=entity("w_client",0),wb=entity("w_both",KILN_PROGRAM_HOST_ONLY),
        wp=entity("w_prediction",0);
    check(reserve_program_world("writer","s",&ws,kWorldBitServer)==KILN_OK && reserve_program_world("writer","c",&wc,kWorldBitClient)==KILN_OK &&
          reserve_program_world("writer","b",&wb,kWorldBitServer|kWorldBitClient)==KILN_OK &&
          reserve_program_world("writer","p",&wp,kWorldBitPrediction)==KILN_OK,"four reservations, one per world");
    auto text=[&](const char* key) {
        uint32_t n=0;
        if (program_reservation(kstr("writer"),kstr(key),nullptr,0,&n)!=KILN_OK) return std::string("?");
        std::string t(n,'\0');
        program_reservation(kstr("writer"),kstr(key),t.data(),n,&n);
        return t;
    };
    const std::string ts=text("s"),tc=text("c"),tb=text("b"),tp=text("p");
    check(ts.find("world=")==std::string::npos && ts.size()>=26 && ts.compare(ts.size()-26,26,"flags=00000010\ninterval=1\n")==0,
          "a server reservation's snapshot has no world line: the text it had before 0.2.0-dev.29");
    check(tc.size()>13 && tc.compare(tc.size()-13,13,"world=client\n")==0 && tc.find("read=RenderTransform\n")!=std::string::npos,
          "a client reservation's snapshot ends with world=client");
    check(tb.size()>11 && tb.compare(tb.size()-11,11,"world=both\n")==0 && tp.size()>17 && tp.compare(tp.size()-17,17,"world=prediction\n")==0,
          "both and prediction say so too");
    check(tc.substr(0,tc.size()-13)==tp.substr(0,tp.size()-17) && tc!=tp,
          "the same lists and flags for another world: another reservation (a rebuild under one key is refused until a restart)");
    g_client_on=false;
    reset_program_bank_for_test();
    // world-writes-slots (0.2.0-dev.32.11): the engine orders a program's slots by the world's type indices, which need
    // not follow name order (Durability #5 < Fuel #10 < WeaponGemSlot #30 < Health #40; by name Health comes before
    // WeaponGemSlot). A raw consumer's program that lists them is still refused (it may hold a provisional slot), now
    // with the group, the names and their indices; the tracked writer is laid out by the world's indices instead.
    {
        static std::vector<uint8_t> table(0x40+896*0x30);
        static uintptr_t registry[64]{};
        std::fill(table.begin(),table.end(),0);
        const uintptr_t w1=reinterpret_cast<uintptr_t>(table.data());
        L.programs_count=0;L.programs_table=0x40;L.programs_stride=0x30;L.programs_max=896;L.entry_id=8;
        L.world_storage=0x10;L.reg_components=8;L.reg_templates=16;L.reg_singletons=24;F.singletons=true;
        const uintptr_t reg=reinterpret_cast<uintptr_t>(registry);
        std::memcpy(table.data()+0x10,&reg,8);
        *reinterpret_cast<uint16_t*>(w1)=10;  // ten of the game's programs
        engine_on=true;engine_skip.clear();
        auto c=[](const char* n) {return fnv1a(n,fnv1a("keen::ecs::"));};
        known_components={{c("Durability"),5},{c("Fuel"),10},{c("WeaponGemSlot"),30},{c("Health"),40},{c("SpawnTime"),20},
                          {fnv1a("impact::AttributeRegistry"),3}};
        g_registered_once=false;
        const KilnStr ow[]={kstr("Health"),kstr("Fuel"),kstr("Durability"),kstr("WeaponGemSlot")};
        const KilnStr orr[]={kstr("SpawnTime")};
        const KilnStr sr[]={kstr("impact::AttributeRegistry")};
        auto writer_desc=[&](const char* name) {
            KilnProgramDesc d{};
            d.size=sizeof d;d.flags=KILN_PROGRAM_SYSTEM|KILN_PROGRAM_HOST_ONLY;d.name=kstr(name);
            d.update=[](KilnProgramCtx*,void*) {};
            d.singletons_read=KilnNames{sr,1,0};d.singletons_read_optional=1;
            d.other_read=KilnNames{orr,1,0};
            d.other_write=KilnNames{ow,4,0};
            return d;
        };
        KilnProgramDesc raw=writer_desc("raw_consumer"),own=writer_desc("kiln_world_writes");
        own.flags|=KILN_INTERNAL_PROGRAM_WORLD_SLOTS_33X;
        KilnHandle hraw=0,hown=0;
        check(register_program(g_owner,&raw,&hraw,false)==KILN_OK && register_program(g_owner,&own,&hown,false)==KILN_OK,
              "a raw consumer and the write program, same lists");
        check(program_slot(hraw,KILN_SLOT_OTHER_WRITE,kstr("Health"))==5 && program_slot(hraw,KILN_SLOT_OTHER_WRITE,kstr("WeaponGemSlot"))==6,
              "before the world: provisional slots by name (what a raw consumer may hold)");
        program_set_prune(hown,[](std::string_view name) {pruned_names.emplace_back(name);});
        last_error.clear();
        register_into(w1);
        auto st=[&](KilnHandle h) { KilnProgramInfo x{};x.size=sizeof x;program_info(h,&x);return x.state; };
        check(st(hraw)==KILN_PROGRAM_REFUSED,"the raw-layout guard stays: name order is not the engine's, the raw consumer is refused");
        check(last_error.find("program raw_consumer refused")!=std::string::npos &&
              last_error.find("other_write: Durability #5, Fuel #10, Health #40*, WeaponGemSlot #30*")!=std::string::npos,
              "its refusal names the group, the components and their engine indices");
        check(program_slot(hraw,KILN_SLOT_OTHER_WRITE,kstr("Health"))==5,"and leaves its provisional slots as they were");
        check(st(hown)==KILN_PROGRAM_ACTIVE,"the write program registers in the same world (RED before the fix: refused)");
        WorldSlots map;
        check(program_world_slots(hown,w1,&map) && map.world==w1 && map.iter_qwords==7,"its layout of this world is kept");
        auto slot_of=[&](int list,const char* n) { for (auto& e : map.entries) if (e.list==list && e.name==n) return e.slot; return -1; };
        check(slot_of(L_SREAD,"impact::AttributeRegistry")==1 && slot_of(L_OREAD,"SpawnTime")==2 &&
              slot_of(L_OWRITE,"Durability")==3 && slot_of(L_OWRITE,"Fuel")==4 && slot_of(L_OWRITE,"WeaponGemSlot")==5 &&
              slot_of(L_OWRITE,"Health")==6,"slots in the engine's order: by this world's type index");
        check(!program_world_slots(hown,w1+1,&map),"another world: no layout (a world change invalidates it)");
        check(!program_world_slots(hraw,w1,&map),"a raw consumer has no per-world layout");

        // The first update: each accessor holds the engine type index of its component (planOtherAccessors' typeinfo+0xB2).
        static uint16_t types[64]{};
        for (uint16_t i=0;i<64;++i) types[i]=i;
        auto acc=[&](uint16_t index) { return reinterpret_cast<uint64_t>(&types[index]); };
        uint64_t it[128]{};
        it[0]=1;it[1]=0x1000;it[2]=acc(20);it[3]=acc(5);it[4]=acc(10);it[5]=acc(30);it[6]=acc(40);
        const HeldIndexFn held=[](uint64_t a,uint16_t* out) { *out=*reinterpret_cast<const uint16_t*>(a);return true; };
        const MapIndexFn now=[](uint32_t hash,uint16_t* out) { return map_find_u16(0,hash,out); };
        std::vector<SlotWant> want;
        for (const char* n : {"Health","Fuel","Durability","WeaponGemSlot"}) want.push_back({n,c(n)});
        const SlotWant spawn{"SpawnTime",c("SpawnTime")};
        WriterSlots got;
        std::string why;
        check(program_world_slots(hown,w1,&map),"layout again");
        check(check_writer_slots(map,want,&spawn,"impact::AttributeRegistry",it,128,held,now,got,why) && why.empty(),
              "a permuted type order verifies: every accessor is its component's");
        check(got.slots[c("Health")]==6 && got.slots[c("WeaponGemSlot")]==5 && got.slots[c("Durability")]==3 && got.spawn_slot==2 &&
              got.registry_slot==1,"the writer writes Health through slot 6, the one the engine gave it");
        // A bad accessor: the engine's slot 5 holds Health's index (as a name-order layout would assume)
        it[5]=acc(40);
        why.clear();
        check(!check_writer_slots(map,want,&spawn,"impact::AttributeRegistry",it,128,held,now,got,why),"a bad accessor is refused");
        check(why=="other_write: the accessor at iterator slot 5 holds engine index #40, but 'WeaponGemSlot' is #30 (mismatched)",
              "with its group, slot, component and engine index");
        it[5]=acc(30);
        it[2]=0;
        why.clear();
        check(!check_writer_slots(map,want,&spawn,"",it,128,held,now,got,why) &&
              why.find("other_read: 'SpawnTime' (engine index #20) has no accessor at iterator slot 2")==0,"a missing accessor is refused");
        it[2]=acc(20);
        why.clear();
        auto more=want;
        more.push_back({"Level",c("Level")});
        check(!check_writer_slots(map,more,&spawn,"",it,128,held,now,got,why) &&
              why=="other_write: 'Level' has no slot in this world's layout (missing)","a listed type without a slot is refused");
        why.clear();
        known_components[c("Fuel")]=11;
        check(!check_writer_slots(map,want,&spawn,"",it,128,held,now,got,why) &&
              why=="other_write: 'Fuel' is engine index #11 now, #10 when the program was laid out (mismatched)",
              "a type index that moved since the layout is refused");
        known_components[c("Fuel")]=10;
        why.clear();
        check(!check_writer_slots(map,want,&spawn,"",it,6,held,now,got,why) && why.find("slot 6 of 6")!=std::string::npos,
              "an iterator shorter than the layout is refused");

        // The next world: other type indices, laid out anew; the last world's layout is gone.
        static std::vector<uint8_t> table2(0x40+896*0x30);
        std::fill(table2.begin(),table2.end(),0);
        const uintptr_t w2=reinterpret_cast<uintptr_t>(table2.data());
        std::memcpy(table2.data()+0x10,&reg,8);
        *reinterpret_cast<uint16_t*>(w2)=10;
        known_components[c("Health")]=1;
        register_into(w2);
        check(st(hown)==KILN_PROGRAM_ACTIVE && !program_world_slots(hown,w1,&map) && program_world_slots(hown,w2,&map) &&
              slot_of(L_OWRITE,"Health")==3 && slot_of(L_OWRITE,"WeaponGemSlot")==6,"a new world: its own layout, the old one is invalid");
        known_components[c("Health")]=40;

        // Two names on one engine index: the engine would give them one slot. Refused before the engine is called.
        reset_program_bank_for_test();
        g_registered_once=false;
        known_components[c("Alias")]=10;
        const KilnStr ow2[]={kstr("Fuel"),kstr("Alias")};
        KilnProgramDesc amb=writer_desc("kiln_world_writes");
        amb.other_write=KilnNames{ow2,2,0};
        KilnHandle hamb=0;
        amb.flags|=KILN_INTERNAL_PROGRAM_WORLD_SLOTS_33X;
        check(register_program(g_owner,&amb,&hamb,false)==KILN_OK,"a write program with an alias");
        const int calls=engine_calls;
        last_error.clear();
        register_into(w1);
        check(st(hamb)==KILN_PROGRAM_REFUSED && engine_calls==calls && !program_world_slots(hamb,w1,&map) &&
              last_error.find("other_write: 'Alias' and 'Fuel' are one engine type index (#10)")!=std::string::npos,
              "is refused (ambiguous), the group, names and index in the reason");
        engine_on=false;
        known_components.clear();
        F.singletons=false;
        reset_program_bank_for_test();
    }
    // The world-slots bit (kiln#367/#376; Kiln-internal on 33.x): a program laid out by each world's own type order. A
    // game build that orders its event types differently costs it nothing, where a program of provisional slots is refused.
    {
        static std::vector<uint8_t> tables[3];
        static uintptr_t registry[64]{};
        const uintptr_t reg=reinterpret_cast<uintptr_t>(registry);
        L.programs_count=0;L.programs_table=0x40;L.programs_stride=0x30;L.programs_max=896;L.entry_id=8;
        L.world_storage=0x10;L.reg_components=8;L.reg_templates=16;L.reg_singletons=24;L.reg_events=32;
        F.singletons=F.events=true;engine_on=true;engine_skip.clear();
        auto world=[&](int i) {
            tables[i].assign(0x40+896*0x30,0);
            std::memcpy(tables[i].data()+0x10,&reg,8);
            return reinterpret_cast<uintptr_t>(tables[i].data());
        };
        auto stops=[](uintptr_t at) {
            g_world=at;
            KilnWorldEvent e{};
            e.size=sizeof e;e.event=KILN_WORLD_STOPPING;e.kind=KILN_WORLD_SERVER;e.world=at;
            programs_world_event(&e);
        };
        auto t=[](const char* n) {return fnv1a(n,fnv1a("keen::ecs::"));};
        auto st=[&](KilnHandle h) { KilnProgramInfo x{};x.size=sizeof x;program_info(h,&x);return x.state; };
        auto count=[](const std::string& text,const char* needle) {
            int n=0;
            for (size_t at=text.find(needle);at!=std::string::npos;at=text.find(needle,at+1)) ++n;
            return n;
        };
        api.build_info=[](KilnBuildInfo* out) -> KilnResult {
            std::memset(out->exe_sha256,0,sizeof out->exe_sha256);
            std::memcpy(out->exe_sha256,"0123456789abcdef",16);
            return KILN_OK;
        };
        reset_program_bank_for_test();
        g_registered_once=false;
        // By name: DiedEvent, HitEvent, PickupEvent. This build's type order: Hit, Pickup, Died.
        known_components={{t("DiedEvent"),30},{t("HitEvent"),10},{t("PickupEvent"),20},{t("OtherEvent"),5}};
        const KilnStr in[]={kstr("DiedEvent"),kstr("HitEvent"),kstr("PickupEvent")};
        const KilnStr odd[]={kstr("HitEvent"),kstr("NoSuchEvent")};
        auto desc=[&](const char* name,const KilnStr* events,uint32_t n,uint32_t flags) {
            KilnProgramDesc d{};
            d.size=sizeof d;d.flags=KILN_PROGRAM_SYSTEM|KILN_PROGRAM_HOST_ONLY|flags;d.name=kstr(name);
            d.each=[](KilnProgramCtx*,uint64_t*,KilnEntity,void*) {};
            d.events_in=KilnNames{events,n,0};
            return d;
        };
        const KilnProgramDesc plain=desc("plain",in,3,0),ordered=desc("ordered",in,3,KILN_INTERNAL_PROGRAM_WORLD_SLOTS_33X),
                              unknown=desc("unknown",odd,2,KILN_INTERNAL_PROGRAM_WORLD_SLOTS_33X);
        KilnHandle hp=0,ho=0,hu=0;
        check(register_program(5,&plain,&hp,false)==KILN_OK && register_program(5,&ordered,&ho,false)==KILN_OK &&
              register_program(5,&unknown,&hu,false)==KILN_OK,"a program of each kind, for any owner");
        const KilnProgramDesc declared_events=desc("mod_declaration",in,3,0);
        check(reserve_program("some-mod","events",&declared_events)==KILN_OK,"and a mod's own declaration");
        // A mod's declaration (kiln.programs.json; Kiln.Api's EcsPrograms binds it and asks its slots in the update), laid
        // out by each server world's type order with the Kiln-internal bit, and one whose names follow the world's order
        const KilnStr agree_mod[]={kstr("HitEvent"),kstr("PickupEvent")};
        const KilnProgramDesc declared_same=desc("mod_same_order",agree_mod,2,0);
        check(reserve_program("some-mod","same",&declared_same)==KILN_OK,"and a mod's declaration in the world's order");
        // Who binds decides: only a binding Kiln.Api makes, with an owner Kiln.Host made (kiln.internal.owners v3
        // managed_host; owner 7 here), follows each world's order. A native plugin's binding (owner 8) gets name order and
        // the raw-layout guard, exactly as in 33.23, whether it ever asks program_slot or computes the name-order slots
        // itself, as the 33.23 header describes (F7 of the world-slots fresh review).
        static KilnOwnersInternalApi owners{};
        owners.header={sizeof owners,3};
        owners.managed_host=[](KilnOwner o) -> uint32_t { return o==7 ? 1u : 0u; };
        api.service=[](KilnStr n,uint32_t v) -> const void* {
            return std::string_view(n.ptr,n.len)==KILN_OWNERS_INTERNAL_SERVICE && v<=3 ? &owners : nullptr;
        };
        auto bind=[](KilnOwner owner,const char* key) {
            KilnHandle h=0;
            return bind_program(owner,kstr("some-mod"),kstr(key),[](KilnProgramCtx*,uint64_t*,KilnEntity,void*) {},nullptr,&h);
        };
        const KilnProgramDesc native_events=desc("mod_native",in,3,0),native_same=desc("mod_native_same",agree_mod,2,0);
        check(reserve_program("some-mod","native",&native_events)==KILN_OK && reserve_program("some-mod","native_same",&native_same)==KILN_OK,
              "and two declarations a native plugin binds before a world");
        const KilnProgramDesc asked=desc("mod_asked",in,3,0),late=desc("mod_late",in,3,0),late_same=desc("mod_late_same",agree_mod,2,0);
        check(reserve_program("some-mod","asked",&asked)==KILN_OK && reserve_program("some-mod","late",&late)==KILN_OK &&
              reserve_program("some-mod","late_same",&late_same)==KILN_OK,
              "and three more: one asked from outside its calls, two a native plugin binds once a world runs");
        // a "both" declaration on a dedicated server: only its server world is reserved, so it is laid out per world too,
        // and its boot snapshot still says "both"
        const KilnProgramDesc both_dedicated=desc("mod_both_dedicated",agree_mod,2,0);
        check(reserve_program_world("some-mod","both_dedicated",&both_dedicated,kWorldBitServer,kWorldBitServer|kWorldBitClient)==KILN_OK,
              "and a both declaration where only the server world is reserved");
        auto reserved=[&](const char* key) {
            for (Program* q : g_programs) if (q->reserved_key==key) return static_cast<KilnHandle>(q->slot+1);
            return KilnHandle{0};
        };
        const KilnHandle hm=reserved("events"),hms=reserved("same"),hn=reserved("native"),hns=reserved("native_same"),
                         hq=reserved("asked"),hl=reserved("late"),hls=reserved("late_same"),hbd=reserved("both_dedicated");
        auto snapshot=[&](const char* key) {
            uint32_t n=0;
            program_reservation(kstr("some-mod"),kstr(key),nullptr,0,&n);
            std::string t(n,'\0');
            program_reservation(kstr("some-mod"),kstr(key),t.data(),n,&n);
            return t;
        };
        check(hm && hms && g_programs[hm-1]->engine_slots && g_programs[hms-1]->engine_slots &&
              g_programs[hm-1]->desc.flags==(KILN_PROGRAM_SYSTEM|KILN_PROGRAM_HOST_ONLY) &&
              snapshot("events").find("flags=00000014\ninterval=1\n")!=std::string::npos,
              "a mod's declaration for one world is laid out per world; its engine descriptor and boot snapshot hold no new bit");
        check(hbd && g_programs[hbd-1]->engine_slots && g_programs[hbd-1]->desc.flags==(KILN_PROGRAM_SYSTEM|KILN_PROGRAM_HOST_ONLY) &&
              snapshot("both_dedicated").find("eventsIn=HitEvent,PickupEvent\neventsOut=\nflags=00000014\ninterval=1\nworld=both\n")!=std::string::npos,
              "a both declaration on a dedicated server: per world, its snapshot as in 33.23 (\"both\", no new bit)");
        // without the flag, in an order the world shares (HitEvent #10, PickupEvent #20): as in 33.23, name-order slots
        // before, in and after every world, and the engine's descriptor as it was
        const KilnStr agree[]={kstr("HitEvent"),kstr("PickupEvent")};
        const KilnProgramDesc same=desc("plain_same_order",agree,2,0);
        KilnHandle hs=0;
        check(register_program(5,&same,&hs,false)==KILN_OK,"a plain program whose names follow the world's order");
        auto slot=[&](KilnHandle h,const char* n) {return program_slot(h,KILN_SLOT_EVENT_IN,kstr(n));};
        // as Kiln.Api asks: inside the program's own call (t_prog)
        auto in_call=[&](KilnHandle h,const char* n) {
            Program* const was=t_prog;
            t_prog=g_programs[h-1];
            const int32_t s=slot(h,n);
            t_prog=was;
            return s;
        };
        check(slot(hp,"HitEvent")==2 && slot(ho,"HitEvent")==-1,"before a world: provisional slots by name, or none with the flag");
        check(in_call(hm,"HitEvent")==-1 && in_call(hms,"HitEvent")==-1 && g_programs[hm-1]->engine_slots &&
              g_programs[hms-1]->engine_slots,"a mod's declaration has no slots before a world either, asked in its call");
        check(bind(7,"events")==KILN_OK && g_programs[hm-1]->engine_slots && !g_programs[hm-1]->native_bound,
              "Kiln.Api's binding (an owner Kiln.Host made) keeps a declaration laid out per world");
        last_info.clear();last_error.clear();
        check(bind(8,"native")==KILN_OK && bind(8,"native_same")==KILN_OK && !g_programs[hn-1]->engine_slots &&
              g_programs[hn-1]->native_bound && !g_programs[hns-1]->engine_slots && g_programs[hns-1]->native_bound &&
              last_info.empty() && last_error.empty(),
              "a native plugin's binding: name order and the raw-layout guard from the bind on, before it asks anything");
        check(slot(hn,"HitEvent")==2 && slot(hn,"DiedEvent")==1 && slot(hn,"PickupEvent")==3 && slot(hns,"HitEvent")==1 &&
              slot(hns,"PickupEvent")==2 && in_call(hn,"HitEvent")==2,
              "and its program_slot answers the name-order slots, before a world, in or out of a call, as in 33.23");
        // an ask holds nothing: only the binder decides
        check(slot(hq,"HitEvent")==-1 && g_programs[hq-1]->engine_slots && !g_programs[hq-1]->native_bound,
              "a declaration no native plugin bound, asked outside its calls before a world: no layout yet (-1), nothing held");
        {
            Program* const was=t_prog;
            t_prog=g_programs[ho-1];  // inside another program's call (the flagged native one)
            const int32_t s=slot(hq,"HitEvent");
            t_prog=was;
            check(s==-1 && g_programs[hq-1]->engine_slots,"and asked from inside another program's call: the same");
        }
        check(g_programs[ho-1]->desc.flags==(KILN_PROGRAM_SYSTEM|KILN_PROGRAM_HOST_ONLY),"the engine's descriptor never holds Kiln's own bit");
        last_error.clear();last_info.clear();
        const uintptr_t first=world(0);
        register_into(first);
        // 33.x: the reason is 33.23's own and names no flag (33.x documents none; 1.0's names its public one)
        check(st(hp)==KILN_PROGRAM_REFUSED &&
              last_error.find("program plain refused: the engine's type order differs from name order for these components (name "
                              "order, engine type index; * moves in the engine's order): events_in: DiedEvent #30*, HitEvent #10*, "
                              "PickupEvent #20*\n")!=std::string::npos &&
              last_error.find("WORLD_SLOTS")==std::string::npos && last_error.find("flag")==std::string::npos &&
              last_error.find("native plugin")==std::string::npos,
              "the plain one is refused, as before, and no reason names a flag or a binder");
        check(st(hm)==KILN_PROGRAM_ACTIVE && last_error.find("program some-mod/events refused")==std::string::npos &&
              slot(hm,"HitEvent")==1 && slot(hm,"PickupEvent")==2 && slot(hm,"DiedEvent")==3,
              "a mod's declaration out of the world's order registers, with this world's slots (RED before: refused)");
        // 33.23's reason, word for word (33.x names no flag and no binder)
        check(st(hn)==KILN_PROGRAM_REFUSED &&
              last_error.find("program some-mod/native refused: the engine's type order differs from name order for these components "
                              "(name order, engine type index; * moves in the engine's order): events_in: DiedEvent #30*, "
                              "HitEvent #10*, PickupEvent #20*\n")!=std::string::npos &&
              slot(hn,"HitEvent")==2 && slot(hn,"DiedEvent")==1,
              "F7: a native plugin's binding that never asks program_slot is refused where the order differs, exactly as in "
              "33.23, and keeps its name-order slots (RED before the marker: it ran in this world's type order)");
        check(st(hns)==KILN_PROGRAM_ACTIVE && slot(hns,"HitEvent")==1 && slot(hns,"PickupEvent")==2,
              "and one whose names follow the world's order runs with its name-order slots");
        check(st(hq)==KILN_PROGRAM_ACTIVE && g_programs[hq-1]->engine_slots && slot(hq,"HitEvent")==1 && slot(hq,"PickupEvent")==2 &&
              slot(hq,"DiedEvent")==3,
              "the one asked from outside its calls before the world: this world's slots (the ask held nothing)");
        // a native plugin that binds once the world runs gets what it got in 33.23, where the world had already decided
        check(st(hl)==KILN_PROGRAM_ACTIVE && bind(8,"late")==KILN_ERR_UNAVAILABLE && g_programs[hl-1]->engine_slots &&
              !g_programs[hl-1]->native_bound && g_programs[hl-1]->owner==g_owner && slot(hl,"HitEvent")==1,
              "a native plugin binding a declaration this world runs in another order: KILN_ERR_UNAVAILABLE, as in 33.23 "
              "(refused there), and nothing changes");
        check(bind(8,"late_same")==KILN_OK && st(hls)==KILN_PROGRAM_ACTIVE && !g_programs[hls-1]->engine_slots &&
              g_programs[hls-1]->native_bound && slot(hls,"HitEvent")==1 && slot(hls,"PickupEvent")==2,
              "and one this world runs in name order: bound, with its name-order slots, which are this world's");
        check(st(hms)==KILN_PROGRAM_ACTIVE && slot(hms,"HitEvent")==slot(hs,"HitEvent") && slot(hms,"PickupEvent")==slot(hs,"PickupEvent") &&
              slot(hms,"HitEvent")==1 && slot(hms,"PickupEvent")==2,
              "a mod's declaration in the world's order: the slots name order gives, as in 33.23");
        check(st(hbd)==KILN_PROGRAM_ACTIVE && slot(hbd,"HitEvent")==slot(hs,"HitEvent") && slot(hbd,"PickupEvent")==slot(hs,"PickupEvent"),
              "and so does a both declaration on a dedicated server");
        check(st(ho)==KILN_PROGRAM_ACTIVE,"the flagged one is registered in the same world");
        check(st(hs)==KILN_PROGRAM_ACTIVE && slot(hs,"HitEvent")==1 && slot(hs,"PickupEvent")==2 &&
              g_programs[hs-1]->desc.flags==(KILN_PROGRAM_SYSTEM|KILN_PROGRAM_HOST_ONLY) &&
              last_info.find("program plain_same_order: on this game build")==std::string::npos,
              "without the flag: registered as before, its name-order slots, no line about moved types");
        check(slot(ho,"HitEvent")==1 && slot(ho,"PickupEvent")==2 && slot(ho,"DiedEvent")==3 && slot(ho,"OtherEvent")==-1,
              "program_slot answers in this world's type order; a name it did not declare is still -1");
        check(count(last_info,"0123456789ab")==4 && last_info.find("program ordered: ")!=std::string::npos &&
              last_info.find("program mod_declaration: ")!=std::string::npos && last_info.find("program mod_asked: ")!=std::string::npos &&
              last_info.find("program mod_late: ")!=std::string::npos && last_info.find("program mod_native: ")==std::string::npos &&
              last_info.find("program mod_native_same: ")==std::string::npos &&
              last_info.find("events_in: DiedEvent #30*, HitEvent #10*, PickupEvent #20*")!=std::string::npos,
              "kiln.log names the build and the types that moved, once per program laid out per world, none for a native binding");
        check(st(hu)==KILN_PROGRAM_REFUSED && slot(hu,"HitEvent")==-1 && last_error.find("events_in: unknown event 'NoSuchEvent'")!=std::string::npos,
              "an unknown name still refuses a flagged program, and it has no slots");
        stops(first);
        check(slot(ho,"HitEvent")==-1 && st(ho)==KILN_PROGRAM_PENDING,"the world stopped: no slots until the next one");
        check(in_call(hm,"HitEvent")==-1 && in_call(hms,"HitEvent")==-1 && g_programs[hm-1]->engine_slots,
              "nor for a mod's declaration: its binding asks again in the next world");
        check(slot(hns,"HitEvent")==1 && slot(hns,"PickupEvent")==2 && slot(hls,"HitEvent")==1 && slot(hls,"PickupEvent")==2,
              "a native binding keeps its name-order slots after the stop");
        check(slot(hs,"HitEvent")==1 && slot(hs,"PickupEvent")==2 && slot(hp,"HitEvent")==2,
              "without the flag a program keeps answering its name-order slots after the stop, as in 33.23");
        check(bind(8,"late")==KILN_ERR_UNAVAILABLE && g_programs[hl-1]->engine_slots,
              "the declaration a world ran in another order stays refused to a native plugin after the stop, as in 33.23");
        check(bind(7,"late")==KILN_OK && g_programs[hl-1]->engine_slots && !g_programs[hl-1]->native_bound,
              "while Kiln.Api binds it and it keeps following each world's order");
        // the same order again: nothing new to say; then an order by name: other slots, nothing moved
        last_info.clear();
        const uintptr_t second=world(1);
        register_into(second);
        check(slot(ho,"HitEvent")==1 && last_info.find("0123456789ab")==std::string::npos,"the next world of the same build: said once only");
        check(st(hn)==KILN_PROGRAM_REFUSED && st(hl)==KILN_PROGRAM_ACTIVE && slot(hl,"HitEvent")==1,
              "the native binding refused before stays refused (as in 33.23); Kiln.Api's late binding runs in this world's order");
        stops(second);
        known_components[t("DiedEvent")]=1;
        const uintptr_t third=world(2);
        register_into(third);
        check(slot(ho,"DiedEvent")==1 && slot(ho,"HitEvent")==2 && slot(ho,"PickupEvent")==3 && last_info.find("0123456789ab")==std::string::npos,
              "a world in name order: its own slots, and no line about moved types");
        check(st(hm)==KILN_PROGRAM_ACTIVE && slot(hm,"DiedEvent")==1 && slot(hm,"HitEvent")==2 && slot(hm,"PickupEvent")==3,
              "a mod's declaration in a world of other type indices: that world's slots (two worlds, two layouts)");
        check(st(hns)==KILN_PROGRAM_ACTIVE && !g_programs[hns-1]->engine_slots && slot(hns,"HitEvent")==1 && slot(hns,"PickupEvent")==2 &&
              st(hls)==KILN_PROGRAM_ACTIVE && !g_programs[hls-1]->engine_slots,
              "a native binding stays in name order in every later world");
        // for good: a later world whose order differs from its names refuses a native binding, while the same names that
        // Kiln.Api binds, or nobody does, follow that world's order
        stops(third);
        known_components[t("PickupEvent")]=2;  // Died #1, Pickup #2, Hit #10: PickupEvent now before HitEvent
        last_error.clear();
        register_into(world(0));
        check(st(hns)==KILN_PROGRAM_REFUSED &&
              last_error.find("program some-mod/native_same refused: the engine's type order differs from name order for these "
                              "components (name order, engine type index; * moves in the engine's order): ")!=std::string::npos &&
              st(hls)==KILN_PROGRAM_REFUSED && last_error.find("program some-mod/late_same refused")!=std::string::npos &&
              last_error.find("native plugin")==std::string::npos,
              "for good: a later world whose type order differs from its names refuses a native binding, as in 33.23");
        check(st(hms)==KILN_PROGRAM_ACTIVE && in_call(hms,"PickupEvent")==1 && in_call(hms,"HitEvent")==2 &&
              g_programs[hms-1]->engine_slots && !g_programs[hms-1]->native_bound,
              "while a declaration of the same names that no native plugin bound follows that world's order");
        api.service=nullptr;
        reset_program_bank_for_test();
        known_components.clear();engine_on=false;F.singletons=F.events=false;g_world=0;api.build_info=nullptr;
    }
    // kiln#376 (Maskinen's order_probe_server on 33.23): an EMF mod's program that reads DynamicAggro and CurrentTransform,
    // registered as kiln-emf registers it (SYSTEM|HOST_ONLY, plus the Kiln-internal world-slots bit where kiln.world
    // reports its capability: api_events.cpp, world_slots_flag). The game sorts a component's Dynamic... half under the
    // component's own name (DynamicAggro #7, CurrentTransform #129), so in name order the world refused the program at its
    // start and it never ran; laid out by the world's own order it runs.
    {
        static std::vector<uint8_t> table;
        static uintptr_t registry[64]{};
        const uintptr_t reg=reinterpret_cast<uintptr_t>(registry);
        L.programs_count=0;L.programs_table=0x40;L.programs_stride=0x30;L.programs_max=896;L.entry_id=8;
        L.world_storage=0x10;L.reg_components=8;L.reg_templates=16;L.reg_singletons=24;L.reg_events=32;
        engine_on=true;engine_skip.clear();
        table.assign(0x40+896*0x30,0);
        std::memcpy(table.data()+0x10,&reg,8);
        const uintptr_t world=reinterpret_cast<uintptr_t>(table.data());
        reset_program_bank_for_test();
        g_registered_once=false;
        auto t=[](const char* n) {return fnv1a(n,fnv1a("keen::ecs::"));};
        known_components={{t("CurrentTransform"),129},{t("Durability"),159},{t("DynamicAggro"),7},{t("Health"),239}};
        const KilnStr other[]={kstr("CurrentTransform"),kstr("Durability"),kstr("DynamicAggro"),kstr("Health")};
        const uint32_t emf_bit=(program_capabilities()&KILN_INTERNAL_WORLD_CAP_WORLD_SLOTS_33X)!=0
            ? uint32_t{KILN_INTERNAL_PROGRAM_WORLD_SLOTS_33X} : 0u;
        KilnProgramDesc d{};
        d.size=sizeof d;d.flags=KILN_PROGRAM_SYSTEM|KILN_PROGRAM_HOST_ONLY|emf_bit;d.name=kstr("order_probe_server");
        d.each=[](KilnProgramCtx*,uint64_t*,KilnEntity,void*) {};
        d.other_read=KilnNames{other,4,0};
        KilnHandle h=0;
        check(register_program(5,&d,&h,false)==KILN_OK,"kiln#376: the probe's program is accepted at the call, as on 33.23");
        auto slot=[&](const char* n) {return program_slot(h,KILN_SLOT_OTHER_READ,kstr(n));};
        check(slot("DynamicAggro")==-1 && slot("CurrentTransform")==-1,
              "kiln#376: no slots before a world (kiln-emf asks for them at each program_read_other)");
        last_error.clear();last_info.clear();
        register_into(world);
        KilnWorldProgramInfo info{};
        info.size=sizeof info;
        program_info(h,&info);
        if (info.state!=KILN_PROGRAM_ACTIVE) std::fprintf(stderr,"kiln#376 probe: state %d, kiln.log:\n%s",info.state,last_error.c_str());
        check(info.state==KILN_PROGRAM_ACTIVE && last_error.empty(),
              "kiln#376: DynamicAggro with CurrentTransform, as kiln-emf registers it, runs in a world of the game's type order");
        const int32_t aggro=slot("DynamicAggro");
        check(aggro>0 && slot("CurrentTransform")==aggro+1 && slot("Durability")==aggro+2 && slot("Health")==aggro+3,
              "kiln#376: its slots follow the world (DynamicAggro #7, CurrentTransform #129, Durability #159, Health #239)");
        auto times=[](const std::string& text,const char* needle) {
            int n=0;
            for (size_t at=text.find(needle);at!=std::string::npos;at=text.find(needle,at+1)) ++n;
            return n;
        };
        check(times(last_info,"program order_probe_server: on this game build (unknown) the server world orders types "
                              "differently from their names")==1 &&
              last_info.find("other_read: CurrentTransform #129*, Durability #159*, DynamicAggro #7*, Health #239")!=std::string::npos,
              "kiln#376: kiln.log names the types that moved, once");
        check(g_programs[h-1]->desc.flags==(KILN_PROGRAM_SYSTEM|KILN_PROGRAM_HOST_ONLY),"kiln#376: the engine never sees Kiln's own bit");
        g_world=world;
        KilnWorldEvent stop{};
        stop.size=sizeof stop;stop.event=KILN_WORLD_STOPPING;stop.kind=KILN_WORLD_SERVER;stop.world=world;
        programs_world_event(&stop);
        check(slot("DynamicAggro")==-1 && slot("CurrentTransform")==-1,"kiln#376: no slots once the world stopped, until the next");
        reset_program_bank_for_test();
        known_components.clear();engine_on=false;
    }
    // review-gem-slot-replace: the production declarations and kiln.world's real register/validate path over a
    // fake world/program dump, with and without WeaponGemSlot. Only the optional variant may be refused.
    {
        static std::vector<uint8_t> table(0x40+896*0x30);
        static uintptr_t registry[64]{};
        const uintptr_t world=reinterpret_cast<uintptr_t>(table.data());
        const uintptr_t reg=reinterpret_cast<uintptr_t>(registry);
        L.programs_count=0;L.programs_table=0x40;L.programs_stride=0x30;L.programs_max=896;L.entry_id=8;
        L.world_storage=0x10;L.reg_components=8;L.reg_templates=16;L.reg_singletons=24;L.reg_events=32;
        F.singletons=F.events=true;engine_on=true;engine_skip.clear();
        KilnWorldApi w{};
        w.register_program=[](KilnOwner o,const KilnProgramDesc* d,KilnHandle* h) {return register_program(o,d,h,false);};
        w.program_info=&program_info;
        auto state=[&](KilnHandle h) {KilnWorldProgramInfo i{};i.size=sizeof i;program_info(h,&i);return i.state;};
        auto clear=[] { reset_program_bank_for_test(); };
        for (bool has_socket : {false,true}) {
            std::fill(table.begin(),table.end(),0);std::memcpy(table.data()+0x10,&reg,8);
            g_registered_once=false;known_components.clear();
            const auto d=kitems::items_world_program([](KilnProgramCtx*,void*) {});
            uint16_t index=1;
            for (const KilnNames* list : {&d.singletons_read,&d.singletons_write,&d.other_write,&d.events_out})
                for (uint32_t i=0;i<list->count;++i) {
                    const auto& n=list->items[i];
                    const std::string name(n.ptr,n.len);
                    const bool singleton=list==&d.singletons_read || list==&d.singletons_write;
                    known_components[fnv1a(name,singleton?2166136261u:fnv1a("keen::ecs::"))]=index++;
                }
            if (has_socket) known_components[fnv1a("WeaponGemSlot",fnv1a("keen::ecs::"))]=index++;
            kitems::ItemsWorldPrograms programs;
            check(programs.register_with(&w,g_owner,d.update)==KILN_OK,"items: accepts the production declarations");
            last_error.clear();register_into(world);
            check(state(programs.core)==KILN_PROGRAM_ACTIVE,
                  "items: without WeaponGemSlot the core program still registers (not refused as an unknown read)");
            check(last_error.find("program kiln_items refused")==std::string::npos,
                  "items: missing WeaponGemSlot does not refuse kiln_items");
            check(state(programs.socket)==(has_socket?KILN_PROGRAM_ACTIVE:KILN_PROGRAM_REFUSED),
                  "items: only the optional variant requires WeaponGemSlot");
            if (!has_socket) check(last_error.find("other_read: unknown component 'WeaponGemSlot'")!=std::string::npos,
                                  "items: optional refusal explains the missing component");
            const KilnHandle selected=has_socket?programs.socket:programs.core;
            check(programs.for_update(&w,has_socket?&programs:nullptr)==selected &&
                  programs.for_update(&w,has_socket?nullptr:&programs)==0,
                  "items: exactly one variant processes the queue, independent of callback order");
            check(program_slot(selected,KILN_SLOT_OTHER_READ,kstr("WeaponGemSlot"))==(has_socket?5:-1),
                  "items: only the selected gem-aware variant has a gem accessor");
            check(program_slot(selected,KILN_SLOT_OTHER_WRITE,kstr("Inventory"))==(has_socket?7:6),
                  "items: the selected variant uses its own inventory accessor slot");
            for (uint32_t i=0;i<d.other_write.count;++i)
                check(program_slot(selected,KILN_SLOT_OTHER_WRITE,d.other_write.items[i])>0,
                      "items: all original write accessors remain available");
            if (has_socket) {
                slot_load(static_cast<uint32_t>(programs.socket-1))->state=KILN_PROGRAM_SKIPPED;
                check(programs.for_update(&w,nullptr)==programs.core && programs.for_update(&w,&programs)==0,
                      "items: a skipped optional program cannot suppress the core program");
                w.program_info=[](KilnHandle,KilnWorldProgramInfo*) -> KilnResult {return KILN_ERR_NOT_FOUND;};
                check(programs.for_update(&w,nullptr)==programs.core,"items: unreadable optional state keeps the core program");
                w.program_info=&program_info;
            }
            clear();
        }
        g_registered_once=false;
        // An immediate optional reservation failure (e.g. budget): the already accepted core program remains usable.
        w.register_program=[](KilnOwner o,const KilnProgramDesc* d,KilnHandle* h) {
            return d->user?KILN_ERR_UNAVAILABLE:register_program(o,d,h,false);
        };
        kitems::ItemsWorldPrograms limited;
        check(limited.register_with(&w,g_owner,[](KilnProgramCtx*,void*) {})==KILN_OK && limited.core && !limited.socket &&
              limited.for_update(&w,nullptr)==limited.core && limited.for_update(&w,&limited)==0,
              "items: refusal to reserve the optional program leaves the core program usable");
        clear();known_components.clear();engine_on=false;F.singletons=F.events=false;
    }

    // ---- Batch 2 (plan 2d): hosting client 1792 ceiling, per-world isolation, callback identity across expansion,
    // ---- chunk OOM rollback, owner retirement + second world, real LimitsEngine agreement (observe + prepare/commit) ----
    {
        reset_program_bank_for_test();
        g_registered_once=false;
        g_client_on=true;
        L.programs_max=896;

        // 1. Hosting client bank grows up to 1792 (896 server + 896 client), while each physical table stops at 896.
        //    Also prove callback identity & dispatch across expansion (slots 0, 63, 64, 255, 256, 895, 1791).
        static std::vector<int> hit_counts(kProgramBankMax,0);
        std::fill(hit_counts.begin(),hit_counts.end(),0);
        auto make_counted=[&](const std::string& name,int idx,uint32_t flags) {
            static std::vector<std::string> keep;
            keep.push_back(name);
            KilnProgramDesc d{};
            d.size=sizeof d;d.flags=flags;d.name=kstr(keep.back());
            d.user=&hit_counts[static_cast<size_t>(idx)];
            d.update=[](KilnProgramCtx*,void* u) { ++*static_cast<int*>(u); };
            return d;
        };
        const auto t_reg0=std::chrono::steady_clock::now();
        bool srv_ok=true;
        for (int i=0;i<895;++i) {
            KilnProgramDesc d=make_counted("hc_srv_"+std::to_string(i),i,KILN_PROGRAM_SYSTEM|KILN_PROGRAM_HOST_ONLY);
            KilnHandle h=0;
            srv_ok=srv_ok && register_program(g_owner,&d,&h,false)==KILN_OK && h==static_cast<KilnHandle>(i+1);
        }
        // Server table has 895 + 1 kept writer = 896: another non-writer server program is refused even though bank_max is 1792!
        {
            KilnProgramDesc extra_srv=make_counted("hc_srv_extra",0,KILN_PROGRAM_SYSTEM|KILN_PROGRAM_HOST_ONLY);
            KilnHandle h=0;
            check(register_program(g_owner,&extra_srv,&h,false)==KILN_ERR_UNAVAILABLE && h==0,
                  "hosting client: 896th non-writer server program refused by server-table 896 cap despite 1792 bank");
        }
        // Writer takes server slot #896 (slot index 895).
        {
            KilnProgramDesc wr=make_counted(kWriteProgramName,895,KILN_PROGRAM_SYSTEM|KILN_PROGRAM_HOST_ONLY);
            KilnHandle h=0;
            srv_ok=srv_ok && register_program(g_owner,&wr,&h,false)==KILN_OK && h==896;
        }
        check(srv_ok && programs_registered()==896 && program_quota()==1024,
              "hosting client: 896 server programs grow bank 64 -> 128 -> 256 -> 512 -> 1024");
        // A "both" declaration while server table is full (896/896) and client table is empty (0/896) is refused atomically.
        {
            KilnProgramDesc both_decl=sys("hc_both_overflow");
            both_decl.flags=KILN_PROGRAM_SYSTEM;
            check(reserve_program_world("writer","both_over",&both_decl,kWorldBitServer|kWorldBitClient)==KILN_ERR_UNAVAILABLE &&
                  programs_registered()==896,"both declaration refused atomically when server table is full (zero slot taken)");
        }
        // Client table still has all 896 places free! Fill 896 client programs up to slot 1791 (handle 1792).
        bool cli_ok=true;
        for (int i=0;i<896;++i) {
            KilnProgramDesc d=make_counted("hc_cli_"+std::to_string(i),896+i,KILN_PROGRAM_SYSTEM);
            KilnHandle h=0;
            cli_ok=cli_ok && register_program_world(g_owner,KILN_WORLD_CLIENT,&d,&h)==KILN_OK &&
                   h==static_cast<KilnHandle>(896+i+1);
        }
        const auto reg_1792_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-t_reg0).count();
        check(cli_ok && programs_registered()==1792 && program_quota()==1792,
              "hosting client: 896 server + 896 client reach exact 1792 bank ceiling");
        // 1793rd (client or prediction) is refused by name!
        {
            KilnProgramDesc over_cli=sys("hc_cli_897");
            over_cli.flags=KILN_PROGRAM_SYSTEM;
            KilnHandle h=0;
            check(register_program_world(g_owner,KILN_WORLD_CLIENT,&over_cli,&h)==KILN_ERR_UNAVAILABLE && h==0 &&
                  register_program_world(g_owner,KILN_WORLD_PREDICTION,&over_cli,&h)==KILN_ERR_UNAVAILABLE && h==0,
                  "hosting client: 897th client/prediction entry is refused cleanly at 1792");
        }
        // Verify trampoline identity & dispatch for server slots across chunk and 8-bit boundaries (0, 63, 64, 255, 256, 895)
        // plus client highest slot (1791)!
        uint8_t fake_storage[16]{};
        uint8_t fake_job[128]{};
        uint8_t* sp=fake_storage;
        std::memcpy(fake_job,&sp,sizeof sp);
        L.storage_kind=8;L.job_tpl_count=16;L.job_read_count=20;L.job_write_count=24;L.job_singletons=32;
        L.job_other_tpl_count=40;L.job_other_count=44;L.job_events_in_count=48;L.job_events_out_count=56;
        ProgramCtx pctx{fake_job,0,0};
        for (int s : {0,63,64,255,256,895}) {
            g_programs[static_cast<size_t>(s)]->state.store(KILN_PROGRAM_ACTIVE);
            g_programs[static_cast<size_t>(s)]->desc.update(&pctx);
        }
        bool identity_ok=true;
        for (int s : {0,63,64,255,256,895}) identity_ok=identity_ok && hit_counts[static_cast<size_t>(s)]==1;
        check(identity_ok && hit_counts[1]==0 && hit_counts[65]==0 && hit_counts[254]==0 && hit_counts[894]==0,
              "trampolines 0, 63, 64, 255, 256, 895 dispatch exclusively to their exact Program across expansion");
        // Client slot 1791 dispatch via its own trampoline (kTrampolines[1791]):
        fake_storage[L.storage_kind]=KILN_WORLD_CLIENT;
        g_table_session.store(1);
        g_table_storage[KILN_WORLD_CLIENT].store(reinterpret_cast<uintptr_t>(fake_storage));
        g_table_stopping.store(false);
        Program* last_cli=g_programs[1791];
        last_cli->side[KILN_WORLD_CLIENT].session.store(1);
        last_cli->side[KILN_WORLD_CLIENT].state.store(KILN_PROGRAM_ACTIVE);
        last_cli->side[KILN_WORLD_CLIENT].desc.update(&pctx);
        check(hit_counts[1791]==1 && last_cli->side[KILN_WORLD_CLIENT].desc.update==kTrampolines[1791],
              "highest bank trampoline 1791 dispatches cleanly on client side");
        // Wide binding handle round-trip at slot 255 (1-based 256) and slot 1791 (1-based 1792):
        const KilnHandle wb256=binding_handle(255,KILN_WORLD_CLIENT,7);
        const KilnHandle wb1792=binding_handle(1791,KILN_WORLD_PREDICTION,42);
        const DecodedHandle d256=decode_handle(wb256),d1792=decode_handle(wb1792);
        check((wb256 & kHandleWideBit)!=0 && d256.valid && d256.slot1==256 && d256.kind==KILN_WORLD_CLIENT && d256.generation==7 &&
              (wb1792 & kHandleWideBit)!=0 && d1792.valid && d1792.slot1==1792 && d1792.kind==KILN_WORLD_PREDICTION && d1792.generation==42,
              "wide binding handles encode and decode slots 256 and 1792 without 8-bit truncation");
        check(unbind_program_world(1792)==KILN_OK && !last_cli->side[KILN_WORLD_CLIENT].open.load(),
              "plain register_program_world handle 1792 unbinds cleanly (not truncated by 8-bit shift)");

        // 2. Chunk allocation OOM rollback: leaves quota, chunks, and g_programs completely unchanged, retry succeeds!
        reset_program_bank_for_test();
        g_client_on=false;
        g_registered_once=false;
        for (int i=0;i<63;++i) { KilnProgramDesc d=sys("oom_"+std::to_string(i)); KilnHandle h=0; register_program(g_owner,&d,&h,false); }
        check(programs_registered()==63 && program_quota()==64 && g_slot_chunks[1].load()==nullptr,"63 before OOM test");
        g_test_chunk_alloc_fail=true;
        {
            KilnProgramDesc d64=sys("oom_63");
            KilnHandle h=0;
            check(register_program(g_owner,&d64,&h,false)==KILN_ERR_UNAVAILABLE && h==0 &&
                  programs_registered()==63 && program_quota()==64 && g_slot_chunks[1].load()==nullptr,
                  "OOM during chunk allocation rolls back cleanly: quota stays 64, no leaked chunk, no partial slot");
        }
        g_test_chunk_alloc_fail=false;
        {
            KilnProgramDesc d64=sys("oom_63");
            KilnHandle h=0;
            check(register_program(g_owner,&d64,&h,false)==KILN_OK && h==64 && program_quota()==128 && g_slot_chunks[1].load()!=nullptr,
                  "retry after OOM succeeds and grows bank to 128");
        }

        // 3. Old owner retirement past slot 64 & second server world: slot index never reused, rebinds cleanly, runs in world 2!
        reset_program_bank_for_test();
        g_registered_once=false;
        for (int i=0;i<66;++i) {
            KilnProgramDesc d=sys("retire_decl_"+std::to_string(i));
            check(reserve_program("mod-retire","k"+std::to_string(i),&d)==KILN_OK,"reserve past 64");
        }
        check(programs_registered()==66 && program_quota()==128,"66 declarations grow bank to 128");
        KilnHandle hb70=0;
        check(bind_program(101,kstr("mod-retire"),kstr("k65"),[](KilnProgramCtx*,uint64_t*,KilnEntity,void* u) {
            ++*static_cast<int*>(u);
        },&hit_counts[65],&hb70)==KILN_OK && hb70==66,"bind declaration at slot 66 (>64)");
        // Unregister/retire owner 101 -> slot stays allocated (never reused), owner returns to g_owner, new owner binds same slot!
        check(unregister_program(hb70)==KILN_OK && g_programs[65]->owner==g_owner && programs_registered()==66,
              "owner retirement releases binding without freeing or reusing callback slot 66");
        KilnHandle hb70_new=0;
        check(bind_program(100,kstr("mod-retire"),kstr("k65"),[](KilnProgramCtx*,uint64_t*,KilnEntity,void* u) {
            ++*static_cast<int*>(u);
        },&hit_counts[65],&hb70_new)==KILN_OK && hb70_new==66,"new owner rebinds exact same slot 66");
        // Finalized world refusal + world 1 -> stop -> world 2 with occupancy 895/896 (another loader)!
        static std::vector<uint8_t> wbuf(0x40+896*0x30);
        std::fill(wbuf.begin(),wbuf.end(),0);
        const uintptr_t ww=reinterpret_cast<uintptr_t>(wbuf.data());
        L.programs_count=0x10;L.programs_table=0x40;L.programs_stride=0x30;L.programs_max=896;L.entry_id=8;
        L.world_storage=0x20;L.storage_kind=8;
        static uint8_t srv_storage[16]{};
        srv_storage[8]=KILN_WORLD_SERVER;
        const uintptr_t sptr=reinterpret_cast<uintptr_t>(srv_storage);
        std::memcpy(wbuf.data()+0x20,&sptr,8);
        wbuf[0]=1;  // finalized world!
        engine_on=true;engine_calls=0;
        on_world(ww);
        check(engine_calls==0 && g_programs[65]->state.load()==KILN_PROGRAM_PENDING,
              "finalized world refuses all registrations without calling RegisterProgram");
        wbuf[0]=0;
        // World 1: 800 existing programs -> all 66 register (800 -> 866)
        *reinterpret_cast<uint16_t*>(ww+L.programs_count)=800;
        on_world(ww);
        check(g_programs[65]->state.load()==KILN_PROGRAM_ACTIVE && *reinterpret_cast<uint16_t*>(ww+L.programs_count)==866,
              "world 1 registers all 66 programs past old 64 cap");
        // Stop world 1 -> state goes PENDING -> World 2 has 895/896 (game + other loader): only 1 registers, 65 refused!
        KilnWorldEvent ev_stop{};
        ev_stop.size=sizeof ev_stop;ev_stop.event=KILN_WORLD_STOPPING;ev_stop.kind=KILN_WORLD_SERVER;ev_stop.world=ww;
        programs_world_event(&ev_stop);
        check(g_programs[65]->state.load()==KILN_PROGRAM_PENDING,"stopping world 1 resets server programs to PENDING");
        std::fill(wbuf.begin(),wbuf.end(),0);
        std::memcpy(wbuf.data()+0x20,&sptr,8);
        *reinterpret_cast<uint16_t*>(ww+L.programs_count)=895;
        engine_calls=0;
        register_into(ww);
        check(g_programs[0]->state.load()==KILN_PROGRAM_ACTIVE && g_programs[1]->state.load()==KILN_PROGRAM_REFUSED &&
              g_programs[65]->state.load()==KILN_PROGRAM_REFUSED && engine_calls==1 &&
              *reinterpret_cast<uint16_t*>(ww+L.programs_count)==896,
              "world 2 at 895/896 (game + another loader): exactly 1 registers as #896, remaining 65 refused before engine call");
        engine_on=false;

        // 4. Real kiln::limits::LimitsEngine agreement: the engine's own prepare/commit/cancel (world.callbacks is an active writer
        // since 0.2.0-dev.33.46), then a stand-in that counts the calls.
        reset_program_bank_for_test();
        g_registered_once=false;
        g_client_on=false;
        static kiln::limits::LimitsEngine* g_eng=nullptr;
        static std::string last_json;
        static bool simulate_active_writer=false;
        static KilnOwner retire_during_prepare=0;
        kiln::limits::LimitsEngine eng(
            [](KilnOwner o) { return o!=0 && o!=99; },
            [](std::string j) { last_json=std::move(j); },
            []() { return std::string("2026-12-30T00:00:00Z"); });
        kiln::limits::EngineMeta meta{};
        meta.side=KILN_SIDE_SERVER;
        meta.kiln_version="test";
        eng.set_meta(meta);
        g_eng=&eng;
        static KilnLimitsInternalApi lim_api{};
        lim_api.header={sizeof lim_api,KILN_LIMITS_INTERNAL_VERSION};
        lim_api.lookup=[](KilnStr k,KilnLimitDescriptor* out) -> KilnResult {
            const KilnResult rc=g_eng->lookup(k,out);
            if (rc==KILN_OK && simulate_active_writer && sv(k)=="world.callbacks")
                out->flags|=KILN_LIMIT_DESC_ACTIVE_WRITER|KILN_LIMIT_DESC_DOUBLE_ON_GROW;
            return rc;
        };
        lim_api.prepare=[](const KilnLimitPrepareRequest* req,KilnLimitPrepareReply* out) -> KilnResult {
            if (simulate_active_writer && req && sv(req->key)=="world.callbacks") {
                // the engine's sizing (compute_size) with a ticket the test knows
                out->size=sizeof(*out);
                kiln::limits_util::SizePolicy pol{};
                pol.stock=req->stock_capacity;pol.current=req->current_capacity;pol.floor=req->floor_capacity;
                pol.max_representable=req->max_capacity;pol.quantum=1;pol.changed=true;pol.live_table=true;pol.double_on_grow=true;
                const auto sr=kiln::limits_util::compute_size(req->kiln_used+req->requested_add,req->reserved,pol);
                if (sr.status!=kiln::limits_util::SizeStatus::Ok) {
                    out->admitted=0;out->refusal_code=KILN_LIMIT_REFUSAL_EXCEEDS_MAX;
                    std::snprintf(out->reason,sizeof out->reason,"world.callbacks exceeds %llu",(unsigned long long)req->max_capacity);
                    return KILN_OK;
                }
                if (retire_during_prepare) kiln::retire::mark(retire_during_prepare);
                out->admitted=1;out->ticket=777;out->proposed_capacity=sr.capacity;
                out->needs_extension=sr.expanded?1u:0u;out->total_demand=sr.demand;out->headroom=sr.capacity-sr.demand;
                return KILN_OK;
            }
            return g_eng->prepare(req,out);
        };
        static uint32_t sim_commits=0,sim_cancels=0;
        lim_api.commit=[](const KilnLimitCommit* req,uint64_t* rev) -> KilnResult {
            if (simulate_active_writer && req && req->ticket==777) {
                ++sim_commits;
                KilnLimitObserve obs{};
                obs.size=sizeof obs;obs.owner=req->owner;obs.key=kstr("world.callbacks");
                obs.scope={KILN_LIMIT_SCOPE_PROCESS,KILN_CAPACITY_NO_WORLD_KIND,0,0};
                obs.readiness=KILN_CAPACITY_VALID;obs.stock_capacity=64;obs.effective_capacity=req->actual_capacity;
                obs.game_used=req->actual_game_used;obs.kiln_used=req->actual_kiln_used;obs.reserved=req->actual_reserved;
                obs.flags=(req->flags&KILN_LIMIT_COMMIT_EXPANDED)?uint32_t{KILN_LIMIT_OBSERVE_EXPANDED}:0u;
                obs.phase=req->phase;
                return g_eng->observe(&obs,rev);
            }
            return g_eng->commit(req,rev);
        };
        lim_api.cancel=[](KilnOwner owner,uint64_t ticket,uint32_t code,KilnStr reason) -> KilnResult {
            if (simulate_active_writer && ticket==777) {
                ++sim_cancels;
                KilnLimitObserve obs{};
                obs.size=sizeof obs;obs.owner=owner;obs.key=kstr("world.callbacks");
                obs.scope={KILN_LIMIT_SCOPE_PROCESS,KILN_CAPACITY_NO_WORLD_KIND,0,0};
                obs.flags=KILN_LIMIT_OBSERVE_REFUSAL|KILN_LIMIT_OBSERVE_KEEP_COUNTS;
                obs.readiness=KILN_CAPACITY_VALID;obs.refusal_code=code;obs.reason=reason;obs.requested_add=1;
                return g_eng->observe(&obs,nullptr);
            }
            return g_eng->cancel(owner,ticket,code,reason);
        };
        lim_api.observe=[](const KilnLimitObserve* req,uint64_t* rev) -> KilnResult { return g_eng->observe(req,rev); };
        lim_api.end=[](KilnOwner owner,KilnStr k,const KilnLimitScope* sc) -> KilnResult { return g_eng->end(owner,k,sc); };
        api.service=[](KilnStr n,uint32_t v) -> const void* {
            return sv(n)==KILN_LIMITS_INTERNAL_SERVICE && v==KILN_LIMITS_INTERNAL_VERSION ? &lim_api : nullptr;
        };

        auto check_cb_agrees=[&](const char* label) {
            const ProgramLedger led=program_ledger();
            KilnCapacityInfo room{};
            room.size=sizeof room;
            const KilnResult rc=eng.get_room(kstr("world.callbacks"),KILN_CAPACITY_NO_WORLD_KIND,&room);
            const uint32_t exp_res=led.taken-led.active+led.kept;
            const bool exp_expanded=led.quota>64;
            check(rc==KILN_OK && room.readiness==KILN_CAPACITY_VALID && room.capacity==led.quota &&
                  room.game_used==0 && room.kiln_used==led.active && room.reserved==exp_res &&
                  ((room.flags&KILN_CAPACITY_EXPANDED)!=0)==exp_expanded,label);
        };
        // Mode A: the real engine
        {
            KilnLimitDescriptor desc{};
            desc.size=sizeof desc;
            check(eng.lookup(kstr("world.callbacks"),&desc)==KILN_OK && (desc.flags&KILN_LIMIT_DESC_ACTIVE_WRITER)!=0,
                  "world.callbacks is an active writer in the real engine");
        }
        simulate_active_writer=false;
        observe_callbacks_limits("init");
        check_cb_agrees("LimitsEngine world.callbacks agrees at clean 0/64 (Expanded=false, kept=1)");
        for (int i=0;i<63;++i) { KilnProgramDesc d=sys("lim_a_"+std::to_string(i)); KilnHandle h=0; register_program(g_owner,&d,&h,false); }
        check_cb_agrees("LimitsEngine world.callbacks agrees at 63/64 (kept=1, Expanded=false)");
        { KilnProgramDesc d=sys("lim_a_63"); KilnHandle h=0; register_program(g_owner,&d,&h,false); }
        check_cb_agrees("LimitsEngine world.callbacks agrees after growth to 128 (64 taken, kept=1, Expanded=true)");
        // Declaration + bind + unregister sync:
        {
            KilnProgramDesc md=sys("lim_decl");
            check(reserve_program("lim-mod","k0",&md)==KILN_OK,"reserve under LimitsEngine");
            check_cb_agrees("LimitsEngine world.callbacks agrees after unbound declaration (reserved increases)");
            KilnHandle hb=0;
            check(bind_program(100,kstr("lim-mod"),kstr("k0"),md.each,nullptr,&hb)==KILN_OK,"bind under LimitsEngine");
            check_cb_agrees("LimitsEngine world.callbacks agrees after bind (active increases, reserved decreases)");
            check(unregister_program(hb)==KILN_OK,"unbind under LimitsEngine");
            check_cb_agrees("LimitsEngine world.callbacks agrees after unbind");
        }
        // Mode B: the counting stand-in -> prepare/commit and prepare/OOM/cancel are each called once
        simulate_active_writer=true;
        sim_commits=0;sim_cancels=0;
        {
            KilnProgramDesc d=sys("lim_active_1");
            KilnHandle h=0;
            check(register_program(g_owner,&d,&h,false)==KILN_OK && sim_commits==1,"active-writer mode runs prepare->commit");
            check_cb_agrees("LimitsEngine agrees after active-writer prepare->commit");
        }
        // Force growth past 128 with OOM -> prepare->cancel!
        while (programs_registered()<127) {
            KilnProgramDesc d=sys("lim_fill_"+std::to_string(programs_registered()));
            KilnHandle h=0;
            register_program(g_owner,&d,&h,false);
        }
        g_test_chunk_alloc_fail=true;
        {
            KilnProgramDesc d=sys("lim_oom_128");
            KilnHandle h=0;
            check(register_program(g_owner,&d,&h,false)==KILN_ERR_UNAVAILABLE && sim_cancels==1 && program_quota()==128,
                  "active-writer mode runs prepare->cancel on chunk OOM and keeps quota at 128");
            check_cb_agrees("LimitsEngine agrees after active-writer OOM cancel");
        }
        g_test_chunk_alloc_fail=false;
        {
            // Slot 128 needs another chunk. Revoke after prepare, before either the slot or its side is published.
            g_client_on=true;
            retire_during_prepare=8101;
            KilnProgramDesc d=sys("lim_retired_128");
            d.flags=KILN_PROGRAM_SYSTEM;
            KilnHandle h=1;
            const auto commits=sim_commits;
            check(register_program_world(retire_during_prepare,KILN_WORLD_CLIENT,&d,&h)==KILN_ERR_REVOKED && !h &&
                  sim_cancels==2 && sim_commits==commits && programs_registered()==127 && program_quota()==128 &&
                  !g_slot_chunks[2].load() && !g_side_programs.load(),"retirement during prepare cancels growth without a slot or side");
            retire_during_prepare=0;
            check(register_program(8101,&d,&h,false)==KILN_ERR_REVOKED && !h && sim_cancels==2,
                  "an already retired owner takes no ticket");
            g_client_on=false;
        }
        // Full-world refusal recorded onto world.programs in LimitsEngine:
        *reinterpret_cast<uint16_t*>(ww+L.programs_count)=896;
        engine_on=true;
        register_into(ww);
        engine_on=false;
        const std::string snap_json=eng.snapshot_json();
        check(snap_json.find("\"key\":\"world.programs\"")!=std::string::npos &&
              snap_json.find("program table is full (896 of 896)")!=std::string::npos &&
              snap_json.find("<redacted>")==std::string::npos,
              "world.programs full-table refusal is recorded cleanly (unredacted) in LimitsEngine snapshot JSON");
        std::printf("program bank metrics: 1792 registrations in %lld us; clean extra chunk bytes = 0 B, 896 slots = %zu B, 1792 slots = %zu B\n",
                    static_cast<long long>(reg_1792_us),
                    static_cast<size_t>((896/kProgramChunkSlots-1)*sizeof(SlotChunk)),
                    static_cast<size_t>((kMaxProgramChunks-1)*sizeof(SlotChunk)));
        api.service=nullptr;g_eng=nullptr;simulate_active_writer=false;
        reset_program_bank_for_test();
    }
    std::printf("world program boundaries: %s %d checks, %d failures\n",failures?"FAIL":"PASS",checks,failures);
    return failures?1:0;
}

// Authored, default-off pose handoff observer. No guest mutation or clock fix.
#include "ppu_recomp.h"
#include "warp_pose.h"
#include "warp_pose_core.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <bcrypt.h>
#include <immintrin.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <new>
#include <initializer_list>
namespace {
using motorstorm::warp::Buffer;
using motorstorm::warp::Record;
constexpr unsigned capacity=1u<<20,seconds=60;   // one 60 s window (160 MiB, allocated only when enabled) holds several warps
constexpr char elf_hash[]="3e68c72f8fbd6a30ef30d4535462cf70f1cc86d111f56574adb7dd2c255e0706";
struct State {
    Buffer buffer;
    Record* rows=nullptr;
    std::atomic<bool> enabled{false};
    std::atomic<std::uint64_t> span{1},guest_flip{0};
    std::uint64_t frequency=0,begin=0,deadline=0;
    char directory[2048]{};
};
State state; // Trivial process-lifetime storage; no teardown under detached guests.
#ifdef MOTORSTORM_WARP_POSE_FIXTURE
std::atomic<bool> fixture_finished{false};
#endif
std::uint64_t tick() noexcept {
    LARGE_INTEGER q{};
    return QueryPerformanceCounter(&q)&&q.QuadPart>0?static_cast<std::uint64_t>(q.QuadPart):0;
}
struct HostScope {
    DWORD error=GetLastError();unsigned csr=_mm_getcsr();
    ~HostScope() { _mm_setcsr(csr);SetLastError(error); }
};
bool path(char* out,std::size_t size,const char* leaf) {
    const auto n=std::snprintf(out,size,"%s/%s",state.directory,leaf);
    return n>0 && static_cast<std::size_t>(n)<size;
}
bool marker(const char* leaf) {
    char name[2200];return path(name,sizeof name,leaf)&&GetFileAttributesA(name)!=INVALID_FILE_ATTRIBUTES;
}
bool check_elf(const char* name) {
    BCRYPT_ALG_HANDLE algorithm=nullptr;BCRYPT_HASH_HANDLE hash=nullptr;
    FILE* input=nullptr;unsigned char digest[32]{},bytes[65536];bool ok=false;
    if(BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0)return false;
    if(BCryptCreateHash(algorithm,&hash,nullptr,0,nullptr,0,0)>=0 && (input=std::fopen(name,"rb"))) {
        std::size_t n;ok=true;
        while((n=std::fread(bytes,1,sizeof bytes,input)))
            if(BCryptHashData(hash,bytes,static_cast<ULONG>(n),0)<0){ok=false;break;}
        ok=ok&&!std::ferror(input)&&BCryptFinishHash(hash,digest,sizeof digest,0)>=0;
        std::fclose(input);
        char text[65];for(unsigned i=0;i<32;++i)std::sprintf(text+2*i,"%02x",digest[i]);
        ok=ok&&!std::strcmp(text,elf_hash);
    }
    if(hash)BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm,0);return ok;
}
DWORD WINAPI worker(void*) {
    while(!marker("warp-pose.arm")&&!marker("warp-pose.stop"))Sleep(25);
    const bool armed=marker("warp-pose.arm")&&!marker("warp-pose.stop");
    if(armed) {
        state.begin=tick();state.deadline=state.begin+state.frequency*seconds;
        if(state.begin)state.buffer.open();
        while(state.buffer.active()&&!marker("warp-pose.stop")&&tick()<state.deadline)Sleep(25);
    }
    state.buffer.close();
    // No new writers can enter; admitted appends are short memory copies only.
    while(!state.buffer.quiescent())Sleep(1);
    const auto end=tick(),count=state.buffer.size(),dropped=state.buffer.dropped();
    char binary[2200],manifest[2200];
    if(!path(binary,sizeof binary,"warp-pose.bin")||!path(manifest,sizeof manifest,"warp-pose.json"))return 1;
    FILE* out=std::fopen(binary,"wb");bool ok=out!=nullptr;
    if(out) { ok=std::fwrite(state.rows,sizeof(Record),static_cast<std::size_t>(count),out)==count;ok=std::fclose(out)==0&&ok; }
    unsigned failed=0,unwound=0;
    for(std::uint64_t i=0;i<count;++i) { failed+=(state.rows[i].flags&2)!=0;unwound+=(state.rows[i].flags&4)!=0; }
    const char* reason=!armed?"not_armed":dropped?"capacity":marker("warp-pose.stop")?"owner_stop":"window";
    out=std::fopen(manifest,"wb");if(!out)return 2;
    const bool complete=ok&&armed&&state.begin&&count&&!dropped&&!failed&&!unwound;
    std::fprintf(out,"{\n\"schema\":\"warp-pose-v1-le\",\"record_bytes\":160,\"capacity\":%u,\"records\":%llu,\"dropped\":%llu,\"read_failures\":%u,\"unwound\":%u,\"qpc_frequency\":%llu,\"begin_qpc\":%llu,\"end_qpc\":%llu,\"seconds\":%u,\"stop_reason\":\"%s\",\"writers_quiescent\":true,\"binary_saved\":%s,\"complete\":%s,\"elf_sha256\":\"%s\",\"guest_flip_is_successful_present\":false\n}\n",
        capacity,static_cast<unsigned long long>(count),static_cast<unsigned long long>(dropped),failed,unwound,
        static_cast<unsigned long long>(state.frequency),static_cast<unsigned long long>(state.begin),
        static_cast<unsigned long long>(end),seconds,reason,ok?"true":"false",complete?"true":"false",elf_hash);
    const bool receipt=std::fclose(out)==0;
    std::fprintf(stderr,"[WARP_POSE] %s records=%llu dropped=%llu read_failures=%u reason=%s\n",
        complete&&receipt?"COMPLETE":"INCOMPLETE",static_cast<unsigned long long>(count),static_cast<unsigned long long>(dropped),failed,reason);
    #ifdef MOTORSTORM_WARP_POSE_FIXTURE
    fixture_finished.store(true,std::memory_order_release);
    #endif
    return complete&&receipt?0:3;
}
}
namespace motorstorm::warp {
Scope::Scope(const ppu_context* ctx,unsigned site) noexcept {
    if(!state.buffer.active())return;
    observed_=true;site_=site;object_=static_cast<std::uint32_t>(ctx->gpr[3]);
    related_=static_cast<std::uint32_t>(ctx->gpr[4]);output_=static_cast<std::uint32_t>(ctx->gpr[5]);
    node_=related_;thread_=ctx->thread_id;lr_=ctx->lr;
    std::memcpy(&argument_,&ctx->fpr[1],sizeof argument_);
    span_=state.span.fetch_add(1,std::memory_order_relaxed);record(0);
}
Scope::~Scope() { if(observed_)record(1); }
void Scope::record(unsigned phase) const noexcept {
    if(!state.buffer.active())return;
    HostScope preserve;
    Record r{};r.begin_tick=tick();
    if(!r.begin_tick || r.begin_tick>=state.deadline) { state.buffer.close();return; }
    r.span=span_;r.guest_thread=thread_;r.guest_lr=lr_;r.object=object_;r.related=related_;
    r.kind=site_;r.phase=phase;r.argument_bits=argument_;r.node=node_;
    r.guest_flip=state.guest_flip.load(std::memory_order_relaxed);r.host_thread=GetCurrentThreadId();
    if(std::uncaught_exceptions())r.flags|=4;
    std::uint64_t ea=0;
    if(site_==ChassisCopy)ea=phase?std::uint64_t(object_)+0x90:std::uint64_t(related_)+0xB0;
    else if(site_==TransformRead&&phase)ea=output_;
    else if(site_==HierarchyWrite&&!phase)ea=output_;
    if(!ea)r.flags|=1;
    else {
        r.matrix_ea=static_cast<std::uint32_t>(ea);SIZE_T got=0;unsigned char bytes[64];
        if(!vm_base || ea+sizeof bytes>0x100000000ull || !ReadProcessMemory(GetCurrentProcess(),vm_base+ea,bytes,sizeof bytes,&got)||got!=sizeof bytes)r.flags|=2;
        else for(unsigned i=0;i<16;++i)r.words[i]=(std::uint32_t(bytes[4*i])<<24)|(std::uint32_t(bytes[4*i+1])<<16)|(std::uint32_t(bytes[4*i+2])<<8)|bytes[4*i+3];
    }
    r.end_tick=tick();state.buffer.append(r);
}
}
bool motorstorm_warp_pose_init(const char* elf) {
    const char* enabled=std::getenv("MS_WARP_POSE_TRACE");
    if(!enabled||!std::strcmp(enabled,"0"))return true;
    if(std::strcmp(enabled,"1"))return false;
    const char* directory=std::getenv("MS_WARP_POSE_DIR");
    if(!directory||!*directory||std::strlen(directory)>=sizeof state.directory||!check_elf(elf))return false;
    const DWORD attributes=GetFileAttributesA(directory);
    if(attributes==INVALID_FILE_ATTRIBUTES||!(attributes&FILE_ATTRIBUTE_DIRECTORY))return false;
    std::strcpy(state.directory,directory);
    // Refuse stale arm/stop/output files rather than silently mixing captures.
    for(const char* leaf:{"warp-pose.arm","warp-pose.stop","warp-pose.bin","warp-pose.json"})if(marker(leaf))return false;
    LARGE_INTEGER freq{};if(!QueryPerformanceFrequency(&freq)||freq.QuadPart<=0)return false;
    state.frequency=static_cast<std::uint64_t>(freq.QuadPart);
    state.rows=new(std::nothrow) Record[capacity];if(!state.rows)return false;
    state.buffer.prepare(state.rows,capacity);
    HANDLE thread=CreateThread(nullptr,0,worker,nullptr,0,nullptr);if(!thread)return false;
    CloseHandle(thread);state.enabled.store(true,std::memory_order_release);
    std::fprintf(stderr,"[WARP_POSE] enabled=1 seconds=%u capacity=%u bytes=%llu waiting_for_owner_arm=1\n",
        seconds,capacity,static_cast<unsigned long long>(capacity)*sizeof(Record));
    return true;
}
void motorstorm_warp_pose_present(std::uint32_t frame) noexcept {
    if(state.enabled.load(std::memory_order_relaxed))state.guest_flip.store(frame,std::memory_order_relaxed);
}
#ifdef MOTORSTORM_WARP_POSE_FIXTURE
// Host-only seam; never present in a game binary.
bool warp_pose_fixture_finished() { return fixture_finished.load(std::memory_order_acquire); }
void warp_pose_fixture_open() {
    LARGE_INTEGER f{};QueryPerformanceFrequency(&f);state.frequency=f.QuadPart;
    state.rows=new Record[capacity];state.buffer.prepare(state.rows,capacity);
    state.begin=tick();state.deadline=state.begin+state.frequency*seconds;
    state.enabled=true;state.buffer.open();
}
std::uint64_t warp_pose_fixture_close(const Record** rows) {
    state.buffer.close();while(!state.buffer.quiescent())Sleep(0);
    *rows=state.rows;return state.buffer.size();
}
#endif

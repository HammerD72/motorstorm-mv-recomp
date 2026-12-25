/* Fragment programs that the title loads can be compiled before their first
 * draw. The title-side hook calls rsx_shader_prepare_fragment() with the raw
 * microcode; low-priority workers translate it, compile it and store the
 * bytecode in the checked disk cache. The renderer still owns the bytecode
 * cache, every PSO and every device object: it finds the result as an ordinary
 * disk hit. The caller names the cube and 3D units and, if the program reads a
 * shadow map, the depth view that the renderer will use. A program whose draw
 * state gives another HLSL text (alpha test, texel-space coordinates, aliases,
 * another depth view) compiles as before.
 * RSX_SHADER_PREPARE=1 enables it; it needs the disk cache. */
#ifndef RSX_SHADER_PREPARE_BACKEND_H
#define RSX_SHADER_PREPARE_BACKEND_H
#include "rsx_shader_disk_backend.h"
#include "rsx_fp_decompiler.h"
#include "rsx_fxc_pool.h"
#define RSX_SHADER_PREPARE_THREADS_MAX 16
#define RSX_SHADER_PREPARE_UCODE 16384u        /* the decompiler limit of the renderer */
#define RSX_SHADER_PREPARE_SEEN 8192u          /* power of two */
#define RSX_SHADER_PREPARE_HLSL (256u*1024u)
#define RSX_SHADER_PREPARE_WAIT_MS 2000u
/* A depth texture read with a comparison sampler. width 0 = none. */
typedef struct {u32 unit,width,height,resource_width,resource_height;} rsx_shader_prepare_depth;
typedef struct shader_prepare_job {
    struct shader_prepare_job* next;u32 ctrl,cube_mask,bytes;
    rsx_shader_prepare_depth depth;unsigned char ucode[1];
} shader_prepare_job;
static struct {
    CRITICAL_SECTION lock;CONDITION_VARIABLE work,done;
    HANDLE threads[RSX_SHADER_PREPARE_THREADS_MAX];unsigned count,stopping,busy;
    shader_prepare_job *head,*tail;
    uint64_t compiling[RSX_SHADER_PREPARE_THREADS_MAX]; /* key hash, 0 = none */
    uint64_t seen[RSX_SHADER_PREPARE_SEEN];unsigned seen_count;
    unsigned queued,cached,compiled,failed,waits;
} s_shader_prepare;
static INIT_ONCE s_shader_prepare_once=INIT_ONCE_STATIC_INIT;

static uint64_t shader_prepare_nonzero(uint64_t v){ return v?v:1u; }
/* 1 = the program was not seen before. A full table refuses new programs. */
static int shader_prepare_remember(uint64_t id)
{
    id=shader_prepare_nonzero(id);
    for(unsigned i=(unsigned)(id^(id>>32)),n=0;n<RSX_SHADER_PREPARE_SEEN;i++,n++){
        uint64_t* slot=&s_shader_prepare.seen[i&(RSX_SHADER_PREPARE_SEEN-1u)];
        if(*slot==id)return 0;
        if(!*slot){
            if(s_shader_prepare.seen_count>=RSX_SHADER_PREPARE_SEEN*3u/4u)return 0;
            *slot=id;s_shader_prepare.seen_count++;return 1;
        }
    }
    return 0;
}
static uint64_t shader_prepare_id(uint64_t structural,u32 ctrl,u32 cube_mask,int depth)
{ return structural^(depth?0x165667B19E3779F9ull:0u)^((uint64_t)(ctrl&0x4Eu)*0x9E3779B97F4A7C15ull)^((uint64_t)cube_mask*0xC2B2AE3D27D4EB4Full); }

static void shader_prepare_compile(unsigned slot,const shader_prepare_job* job,char* hlsl,
                                   rsx_fp_constant_block* block)
{
    u32 constants=0;unsigned* result=&s_shader_prepare.failed;
    rsx_depth_sample_view view[16];memset(view,0,sizeof(view));
    if(job->depth.width){
        rsx_depth_sample_view* v=&view[job->depth.unit];v->enabled=v->compare=1;
        v->width=job->depth.width;v->height=job->depth.height;
        v->resource_width=job->depth.resource_width;v->resource_height=job->depth.resource_height;
    }
    int n=job->depth.width
        ? rsx_fp_decompile_buffered_native_depth(job->ucode,job->bytes,job->ctrl,job->cube_mask,view,
                                                 hlsl,RSX_SHADER_PREPARE_HLSL,&constants,block)
        : rsx_fp_decompile_buffered_ex(job->ucode,job->bytes,job->ctrl,job->cube_mask,
                                       hlsl,RSX_SHADER_PREPARE_HLSL,&constants,block);
    if(n>0){
        rsx_shader_key key={hlsl,strlen(hlsl),"guest_fp","main","ps_5_0",0,0};
        uint64_t hash=shader_prepare_nonzero(rsx_shader_key_hash(&key));
        void* bytes=NULL;size_t count=0;
        EnterCriticalSection(&s_shader_prepare.lock);
        s_shader_prepare.compiling[slot]=hash;
        LeaveCriticalSection(&s_shader_prepare.lock);
        if(rsx_shader_disk_load(&s_shader_disk,&key,&bytes,&count)){free(bytes);result=&s_shader_prepare.cached;}
        else{
            ID3DBlob *blob=NULL,*error=NULL;
            HRESULT hr=D3DCompile(key.source,key.bytes,key.name,NULL,NULL,key.entry,key.target,
                                  key.flags1,key.flags2,&blob,&error);
            if(error)error->lpVtbl->Release(error);
            if(SUCCEEDED(hr) && blob &&
               rsx_shader_disk_store(&s_shader_disk,&key,blob->lpVtbl->GetBufferPointer(blob),
                                     blob->lpVtbl->GetBufferSize(blob)))result=&s_shader_prepare.compiled;
            if(blob)blob->lpVtbl->Release(blob);
        }
    }
    EnterCriticalSection(&s_shader_prepare.lock);
    s_shader_prepare.compiling[slot]=0;++*result;
    WakeAllConditionVariable(&s_shader_prepare.done);
    LeaveCriticalSection(&s_shader_prepare.lock);
}
static DWORD WINAPI shader_prepare_worker(LPVOID context)
{
    unsigned slot=(unsigned)(uintptr_t)context;
    char* hlsl=(char*)malloc(RSX_SHADER_PREPARE_HLSL);
    rsx_fp_constant_block* block=(rsx_fp_constant_block*)malloc(sizeof(*block));
    if(!hlsl || !block){free(hlsl);free(block);return 0;}
    for(;;){
        EnterCriticalSection(&s_shader_prepare.lock);
        while(!s_shader_prepare.head && !s_shader_prepare.stopping)
            SleepConditionVariableCS(&s_shader_prepare.work,&s_shader_prepare.lock,INFINITE);
        shader_prepare_job* job=s_shader_prepare.head;
        if(s_shader_prepare.stopping){LeaveCriticalSection(&s_shader_prepare.lock);break;}
        s_shader_prepare.head=job->next;if(!job->next)s_shader_prepare.tail=NULL;
        s_shader_prepare.busy++;
        LeaveCriticalSection(&s_shader_prepare.lock);
        shader_prepare_compile(slot,job,hlsl,block);free(job);
        EnterCriticalSection(&s_shader_prepare.lock);
        int drained=!--s_shader_prepare.busy && !s_shader_prepare.head;
        unsigned q=s_shader_prepare.queued,h=s_shader_prepare.cached,c=s_shader_prepare.compiled,
                 f=s_shader_prepare.failed,w=s_shader_prepare.waits;
        LeaveCriticalSection(&s_shader_prepare.lock);
        if(drained)fprintf(stderr,"[SHADERPREP] queue empty: programs=%u cached=%u compiled=%u failed=%u renderer_waits=%u\n",q,h,c,f,w);
    }
    free(hlsl);free(block);return 0;
}
static BOOL CALLBACK shader_prepare_initialize(PINIT_ONCE once,PVOID arg,PVOID* result)
{
    (void)once;(void)arg;(void)result;
    const char* mode=getenv("RSX_SHADER_PREPARE");
    if(!mode || strcmp(mode,"1"))return TRUE;
    shader_disk_ready();
    if(!s_shader_disk.enabled){fprintf(stderr,"[SHADERPREP] off: no disk cache\n");return TRUE;}
    SYSTEM_INFO info;GetSystemInfo(&info);
    unsigned count=rsx_fxc_default_threads(info.dwNumberOfProcessors);
    InitializeCriticalSection(&s_shader_prepare.lock);
    InitializeConditionVariable(&s_shader_prepare.work);InitializeConditionVariable(&s_shader_prepare.done);
    for(unsigned i=0;i<count;i++){
        HANDLE t=CreateThread(NULL,0,shader_prepare_worker,(LPVOID)(uintptr_t)i,0,NULL);
        if(!t)break;
        SetThreadPriority(t,THREAD_PRIORITY_LOWEST);s_shader_prepare.threads[s_shader_prepare.count++]=t;
    }
    fprintf(stderr,"[SHADERPREP] on: threads=%u\n",s_shader_prepare.count);
    return TRUE;
}
static int shader_prepare_on(void)
{ InitOnceExecuteOnce(&s_shader_prepare_once,shader_prepare_initialize,NULL,NULL);return s_shader_prepare.count!=0; }

/* Any thread. The bytes are copied before the call returns. */
int rsx_shader_prepare_fragment(const void* ucode,u32 max_bytes,u32 ctrl,u32 cube_mask,
                                const rsx_shader_prepare_depth* depth)
{
    if(!ucode || !max_bytes || (depth && depth->unit>=16u) || !shader_prepare_on())return 0;
    if(max_bytes>RSX_SHADER_PREPARE_UCODE)max_bytes=RSX_SHADER_PREPARE_UCODE;
    u32 bytes=0;u64 structural=rsx_fp_structural_hash_sized((const u8*)ucode,max_bytes,0,&bytes);
    if(!structural || !bytes || bytes>max_bytes)return 0;
    /* Like the renderer: a unit that the program does not sample is no input. */
    const u32 units=rsx_fp_texture_units((const u8*)ucode,bytes);
    cube_mask&=units|units<<16;
    if(depth && (!depth->width || !((units>>depth->unit)&1u)))depth=NULL;
    shader_prepare_job* job=(shader_prepare_job*)malloc(sizeof(*job)+bytes);if(!job)return 0;
    memset(&job->depth,0,sizeof(job->depth));if(depth)job->depth=*depth;
    job->next=NULL;job->ctrl=ctrl;job->cube_mask=cube_mask;job->bytes=bytes;memcpy(job->ucode,ucode,bytes);
    EnterCriticalSection(&s_shader_prepare.lock);
    int fresh=!s_shader_prepare.stopping &&
              shader_prepare_remember(shader_prepare_id(structural,ctrl,cube_mask,depth!=NULL));
    if(fresh){
        if(s_shader_prepare.tail)s_shader_prepare.tail->next=job;else s_shader_prepare.head=job;
        s_shader_prepare.tail=job;s_shader_prepare.queued++;WakeConditionVariable(&s_shader_prepare.work);
    }
    LeaveCriticalSection(&s_shader_prepare.lock);
    if(!fresh)free(job);
    return fresh;
}
/* Renderer: a worker may be compiling this very text. Waiting for it ends no
 * later than a second compile would; the caller then reads the disk cache. */
static int shader_prepare_wait(const rsx_shader_key* key)
{
    if(!s_shader_prepare.count)return 0;
    uint64_t hash=shader_prepare_nonzero(rsx_shader_key_hash(key));int waited=0;
    EnterCriticalSection(&s_shader_prepare.lock);
    for(;;){
        unsigned i=0;while(i<s_shader_prepare.count && s_shader_prepare.compiling[i]!=hash)i++;
        if(i==s_shader_prepare.count)break;
        if(!waited){waited=1;s_shader_prepare.waits++;}
        if(!SleepConditionVariableCS(&s_shader_prepare.done,&s_shader_prepare.lock,RSX_SHADER_PREPARE_WAIT_MS))break;
    }
    LeaveCriticalSection(&s_shader_prepare.lock);
    return waited;
}
/* Diagnostics: was this program (with these inputs) handed over earlier? */
static int shader_prepare_was_seen(uint64_t structural,u32 ctrl,u32 cube_mask,int depth)
{
    if(!s_shader_prepare.count)return 0;
    uint64_t id=shader_prepare_nonzero(shader_prepare_id(structural,ctrl,cube_mask,depth));int found=0;
    EnterCriticalSection(&s_shader_prepare.lock);
    for(unsigned i=(unsigned)(id^(id>>32)),n=0;n<RSX_SHADER_PREPARE_SEEN;i++,n++){
        uint64_t v=s_shader_prepare.seen[i&(RSX_SHADER_PREPARE_SEEN-1u)];
        if(v==id)found=1;
        if(v==id || !v)break;
    }
    LeaveCriticalSection(&s_shader_prepare.lock);return found;
}
/* Called once, before the process ends. A worker inside D3DCompile that does
 * not return in time keeps the storage; it touches no renderer state. */
static void shader_prepare_finish(void)
{
    if(!s_shader_prepare.count)return;
    EnterCriticalSection(&s_shader_prepare.lock);
    s_shader_prepare.stopping=1;
    while(s_shader_prepare.head){shader_prepare_job* j=s_shader_prepare.head;s_shader_prepare.head=j->next;free(j);}
    s_shader_prepare.tail=NULL;
    WakeAllConditionVariable(&s_shader_prepare.work);
    LeaveCriticalSection(&s_shader_prepare.lock);
    WaitForMultipleObjects(s_shader_prepare.count,s_shader_prepare.threads,TRUE,5000);
}
#endif

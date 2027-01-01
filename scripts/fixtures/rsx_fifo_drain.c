/* rsx_fifo_drain.c -- the drain of cellGcmSys.c with the real decoder, in the
 * four forms of its switches (RSX_FIFO_BLOCK 0 and 1, RSX_FIFO_RUN 0 to 2),
 * against one word at a time.
 *
 * The random streams of rsx_fifo_run.c stand in guest memory as the command
 * ring. Three things differ from the walk of that file:
 *   - the ring lies in the alias window of the guest, where neighbouring 4 KiB
 *     pages have their bytes in different places, and it crosses from one IO
 *     page of 1 MB into another. A packet across a page is no packet of one
 *     pointer;
 *   - the title publishes the put offset in small steps, so most passes end
 *     inside a page;
 *   - FIFO_BUDGET packets end a pass (the check builds the drain with it).
 * After each pass the get offset must stand at a packet, not past put, and not
 * further than the budget allows. At each draw the state and the bindings must
 * equal those of the reference. */
#include <stdatomic.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <sys/mman.h>
#include "../../runtime/platform/win32_compat.h"
#endif
/* rsx_commands.c calls an external vm_write32; the one of ppu_memory.h is
 * static. The state of the drain is static too: its init hands it out. */
#include "rsx_commands.h"
static void drain_state_init(rsx_state* state);
#define vm_write32 drain_vm_write32
#define rsx_state_init drain_state_init
#include GCM_SOURCE
#undef rsx_state_init
#undef vm_write32

#define RSX_FIFO_DRAIN 1
#define FLIP_WORD (GCM_FLIP_MARKER | 1u)
#define main run_main
#include "rsx_fifo_run.c"
#undef main

static rsx_state* drained;
static void drain_state_init(rsx_state* state) { rsx_state_init(state); drained = state; }

uint8_t* vm_base;
uint32_t ppu_vm_size;
int g_resv_store_active;
uint32_t g_ww_lo, g_ww_hi;
volatile int g_spu_coh_armed;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
int spu_coh_is_reserved(uint32_t a) { (void)a; return 0; }
void spu_coh_notify_write(uint32_t a) { (void)a; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
void rsx_fps_stats_on_flip(void) {}
void rsx_d3d12_composite_from_offscreen(u32 raw_off) { (void)raw_off; }
int rsx_draw_engine_enabled(void) { return 0; }
void rsx_draw_engine_method(u32 method, u32 arg) { (void)method; (void)arg; }
int rsx_live_draw_enabled(void) { return 0; }
void rsx_live_draw_method(u32 method, u32 arg) { (void)method; (void)arg; }
void rsx_live_draw_note_resolve(u32 a, u32 b, u32 c, u32 d) { (void)a; (void)b; (void)c; (void)d; }
int rsx_live_draw_blit(u32 a, u32 b, u32 c, u32 d, u32 e, u32 f, u32 w, u32 h)
{ (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)w; (void)h; return 0; }
int rsx_live_draw_resolve_blit(u32 a, u32 b, u32 c, u32 d, u32 e, u32 f, u32 g, u32 h,
                               u32 x, u32 y, u32 w, u32 hh)
{ (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h; (void)x; (void)y; (void)w; (void)hh; return 0; }
void rsx_raise_user_cmd(u32 arg) { (void)arg; }
ps3_guest_caller_fn g_ps3_guest_caller;
PPU_THREAD_LOCAL ppu_context* g_active_ctx;
void ppu_dump_guest_stack(ppu_context* c, const char* t) { (void)c; (void)t; }
void ppu_dump_bctrl_ring(uint32_t id, const char* t) { (void)id; (void)t; }

/* The ring: IO pages 0 and 1 stand at two places of the alias window. Each of
 * their 512 guest pages has its bytes at another place of BACKING. */
#define WINDOW_A 0x46000000u
#define WINDOW_B 0x4A000000u
#define BACKING  0x10000000u
#define RING_IO  0x000E0000u     /* 128 KiB before the end of IO page 0 */
static u32 backing_of(u32 page) { return BACKING + ((page * 167u) & 511u) * 4096u; }
uint32_t sysmem_spu_alias_fixup(uint32_t ea)
{
    if (ea >> 20 == WINDOW_A >> 20) return backing_of((ea >> 12) & 255u) + (ea & 4095u);
    if (ea >> 20 == WINDOW_B >> 20) return backing_of(256u + ((ea >> 12) & 255u)) + (ea & 4095u);
    return ea;
}

static u32 edge_count, *edges;    /* the offset of each packet, and the end */
static void find_edges(void)
{
    u32 off = 0;
    edge_count = 0;
    while (off < stream_bytes) {
        const u32 w = at(off), type = w >> 29;
        edges[edge_count++] = off;
        off += (type == 0 || type == 2) && !(w & 3u) ? 4u + ((w >> 18) & 0x7FFu) * 4u : 4u;
    }
    edges[edge_count] = off;
}

static void drain_arrays(void* u, u32 p, u32 f, u32 c) { states[1] = *drained; on_arrays(u, p, f, c); }
static void drain_indexed(void* u, u32 p, u32 f, u32 c) { states[1] = *drained; on_indexed(u, p, f, c); }
static void drain_clear(void* u, u32 flags, u32 color, float d, u8 s) { states[1] = *drained; on_clear(u, flags, color, d, s); }

int main(void)
{
    static rsx_backend plain, through;
    unsigned draws = 0, passes = 0, inside = 0, by_budget = 0;
#ifdef _WIN32
    vm_base = VirtualAlloc(NULL, 1ull << 32, MEM_RESERVE, PAGE_NOACCESS);
    if (!vm_base || !VirtualAlloc(vm_base, 0x10000, MEM_COMMIT, PAGE_READWRITE) ||
        !VirtualAlloc(vm_base + BACKING, 0x200000, MEM_COMMIT, PAGE_READWRITE) ||
        !VirtualAlloc(vm_base + VM_HLE_INJECT_BASE, 0x10000, MEM_COMMIT, PAGE_READWRITE)) { printf("FAIL guest memory\n"); return 1; }
#else
    vm_base = mmap(NULL, 1ull << 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (vm_base == MAP_FAILED) { printf("FAIL guest memory\n"); return 1; }
#endif
    s_ea_address_table[0] = (u16)(WINDOW_A >> 20);
    s_ea_address_table[1] = (u16)(WINDOW_B >> 20);
    s_gcm_syscall_mode = 1;
    plain.set_render_target = on_target; plain.set_viewport = on_viewport; plain.set_blend = on_blend;
    plain.set_depth_stencil = on_depth; plain.set_color_mask = on_mask; plain.set_alpha_test = on_alpha;
    plain.set_shader = on_shader; plain.set_vertex_attribs = on_vertex; plain.bind_texture = on_texture;
    plain.draw_arrays = on_arrays; plain.draw_indexed = on_indexed; plain.clear = on_clear;
    through = plain;
    through.draw_arrays = drain_arrays; through.draw_indexed = drain_indexed; through.clear = drain_clear;
    for (int i = 0; i < 2; i++) { rows[i] = (Row*)calloc(ROWS, sizeof(Row)); rsx_state_init(&states[i]); }
    stream_bytes = 256u * 1024u;
    stream = (unsigned char*)malloc(stream_bytes);
    edges = (u32*)malloc((stream_bytes / 4u + 2u) * sizeof(u32));
    for (unsigned round = 0; round < 12u && !fails; round++) {
        make(stream_bytes);
        find_edges();
        for (u32 off = 0; off < stream_bytes; off += 4096u)
            memcpy(vm_base + backing_of((RING_IO + off) >> 12), stream + off, 4096u);
        row_count[0] = row_count[1] = 0;
        rsx_set_backend(&plain);
        walk(0);
        rsx_set_backend(&through);
        side = 1;
        s_fifo_getoff = RING_IO;
        for (u32 get = 0, put = 0; get < edge_count;) {
            if (get == put) put += 1u + rnd() % 60u;
            if (put > edge_count) put = edge_count;
            drain_vm_write32(GCM_CONTROL_GUEST_ADDR + 0, RING_IO + edges[put]);
            cellGcm_rsx_process_fifo();
            (void)cellGcm_take_flip_pending_synced();
            passes++;
            const u32 now = s_fifo_getoff - RING_IO, before = get;
            while (get < edge_count && edges[get] < now) get++;
            if (edges[get] != now) { printf("FAIL round %u: get 0x%X stands inside a packet\n", round, now); return 1; }
            if (get > put) { printf("FAIL round %u: get passed put\n", round); return 1; }
            if (get == before) { printf("FAIL round %u: a pass without progress at 0x%X\n", round, now); return 1; }
            if (get - before > FIFO_BUDGET) { printf("FAIL round %u: %u packets in a pass with a budget of %u\n", round, get - before, (u32)FIFO_BUDGET); return 1; }
            if (get - before == FIFO_BUDGET) by_budget++;
            if (now & 4095u) inside++;
        }
        compare("drain, stream", round);
        draws += row_count[0];
    }
    if (!fails && (inside < 200u || by_budget < 200u)) { printf("FAIL the passes end too seldom inside a page (%u) or by the budget (%u)\n", inside, by_budget); fails++; }
    if (fails) return 1;
    printf("PASS: %u draws in %u passes; %u ended inside a page, %u by the budget\n", draws, passes, inside, by_budget);
    return 0;
}

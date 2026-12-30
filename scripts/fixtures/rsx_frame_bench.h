/* A frame bench: the complete D3D12 backend draws authored frames without a
 * window and without a title. The command registers, the microcode translators,
 * the vertex fetchers, the marks of the guest pages and the backend are the
 * real ones; the guest memory, the programs, the meshes and the few functions
 * of the game side are authored here.
 *
 * Include it in the one source file of a fixture. Link it with rsx_commands.c,
 * rsx_dispatch.c, rsx_fp_decompiler.c, rsx_vp_decompiler.c, rsx_texture_layout.c,
 * rsx_vertex_fetch.c, rsx_vertex_compact.c, rsx_fps_stats.c, rsx_capture_event.c.
 * Run it with RSX_HEADLESS=1, and RSX_D3D12_WARP=1 for the software adapter. */
#ifndef RSX_FRAME_BENCH_H
#define RSX_FRAME_BENCH_H
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

/* The clock of the backend. A fixture can stop it: then a delay of the backend
 * ends when the fixture says so, on a slow machine too. */
static volatile LONG64 bench_clock;   /* 0: the clock of the host */
static ULONGLONG bench_ticks(void) { const LONG64 stopped = bench_clock; return stopped ? (ULONGLONG)stopped : GetTickCount64(); }
#define GetTickCount64 bench_ticks

#include "rsx_d3d12_backend.c"
#include "rsx_test_programs.h"
#include "memory/guest_read_sync.c"

uint8_t* vm_base;
#define LOCAL 0xC0000000u
#define IO    0x10000000u
u32 cellGcmResolveLocated(int local, u32 offset) { return (local ? LOCAL : IO) + offset; }
/* The title maps its main memory at the low offsets. So an offset alone does not tell where a target of video memory is. */
u32 cellGcmResolveOffset(u32 offset) { return offset < 0x0F600000u ? IO + offset : LOCAL + offset; }
u32 cellGcmResolveIO(u32 offset) { return IO + offset; }
int cellGcmOffsetIsDisplay(u32 offset) { return offset == 0; }
void* cellGcm_fifo_kick_event(void) { return NULL; }
u32 cellGcm_flip_request_count(void) { return 0; }
static int bench_fifo_busy;           /* 1: the title published commands that the walker did not read yet */
int cellGcm_with_fifo_boundary(CellGcmFifoBoundaryHandler handler, void* opaque) { return handler && !bench_fifo_busy ? handler(opaque) : 0; }
void cellGcm_set_drain_boundary(CellGcmFifoBoundaryHandler handler, void* opaque) { (void)handler; (void)opaque; }
u32 rsx_find_vram_upload(u32 offset) { (void)offset; return 0; }
void rsx_reset_upload_claims(void) {}
void ps3_ms(const char* key) { (void)key; }
int loadtime_on(void) { return 0; }
void loadtime_event(const char* kind, const char* detail) { (void)kind; (void)detail; }
int vm_watch_enable(void) { return 0; }
uint64_t vm_watch(uint32_t ea, uint32_t len) { (void)ea; (void)len; return 0; }
int vm_clean_since(uint32_t ea, uint32_t len, uint64_t epoch) { (void)ea; (void)len; (void)epoch; return 0; }
void vm_watch_stats(vm_watch_stats_t* out) { memset(out, 0, sizeof *out); }
uint32_t ppu_hle_inject_base = 0x20000000u;
static void be32(u32 ea, u32 v) { u8* p = vm_base + ea; p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; }
void vm_write32(uint64_t ea, uint32_t v) { be32((u32)ea, v); }

static rsx_state g_st;
static void m(u32 method, u32 data) { rsx_process_method(&g_st, method, data); }
static u32 fbits(float f) { u32 w; memcpy(&w, &f, 4); return w; }

#define V_MESH    0x00100000u                    /* main memory */
#define FP_AT(i)  (0x00020000u + 0x1000u * (i))  /* main memory */
enum { FP_COL, FP_TEX };                         /* the colour; texture 0 at coordinate 0 */

static u32 g_vtx;               /* bytes used of V_MESH */
typedef struct { float p[4], c[4], t[4]; } V;
static u32 mesh(const V* v, u32 n)
{
    const u32 at = V_MESH + g_vtx;
    for (u32 i = 0; i < n * 12; i++) be32(IO + at + i * 4, fbits(((const float*)v)[i]));
    g_vtx += n * sizeof(V);
    return at;
}
static void programs(void)
{
    u8 vp[48];
    rsx_test_vp_mov_out(vp +  0, 0, RSX_TEST_VP_SWZ_IDENT, 0, 0);
    rsx_test_vp_mov_out(vp + 16, 3, RSX_TEST_VP_SWZ_IDENT, 1, 0);
    rsx_test_vp_mov_out(vp + 32, 8, RSX_TEST_VP_SWZ_IDENT, 7, 1);
    m(NV4097_SET_TRANSFORM_PROGRAM_LOAD, 0);
    for (u32 k = 0; k < 12; k++) {
        const u8* w = vp + k * 4;
        m(NV4097_SET_TRANSFORM_PROGRAM + (k & 31) * 4, (u32)w[0] | ((u32)w[1] << 8) | ((u32)w[2] << 16) | ((u32)w[3] << 24));
    }
    m(NV4097_SET_TRANSFORM_PROGRAM_START, 0);
    rsx_test_fp_mov_r0_col0(vm_base + IO + FP_AT(FP_COL), RSX_TEST_FP_SWZ_IDENT);
    rsx_test_fp_tex_r0_tc0(vm_base + IO + FP_AT(FP_TEX), 0);
}
static void target(u32 off, u32 w, u32 h, u32 colour, u32 aa, u32 pitch, u32 zeta)
{
    m(NV4097_SET_CONTEXT_DMA_COLOR_A, CELL_GCM_CONTEXT_DMA_MEMORY_FRAME_BUFFER);
    m(NV4097_SET_CONTEXT_DMA_ZETA, CELL_GCM_CONTEXT_DMA_MEMORY_FRAME_BUFFER);
    m(NV4097_SET_SURFACE_FORMAT, colour | (2u << 5) | (1u << 8) | (aa << 12));
    m(NV4097_SET_SURFACE_COLOR_AOFFSET, off);
    m(NV4097_SET_SURFACE_PITCH_A, pitch);
    m(NV4097_SET_SURFACE_ZETA_OFFSET, zeta);
    m(NV4097_SET_SURFACE_PITCH_Z, pitch);
    m(NV4097_SET_SURFACE_COLOR_TARGET, 1);
    m(NV4097_SET_SURFACE_CLIP_HORIZONTAL, w << 16);
    m(NV4097_SET_SURFACE_CLIP_VERTICAL, h << 16);
    m(NV4097_SET_VIEWPORT_HORIZONTAL, w << 16);
    m(NV4097_SET_VIEWPORT_VERTICAL, h << 16);
}
/* One level in video memory. With `cube`, the first of six faces of w x w. */
static void texture(u32 off, u32 w, u32 h, u32 fmt, u32 pitch, int linear, int cube)
{
    m(NV4097_SET_TEXTURE_OFFSET, off);
    m(NV4097_SET_TEXTURE_ADDRESS, 0x00030303u);
    m(NV4097_SET_TEXTURE_FILTER, linear ? 0x02022000u : 0x01012000u);
    m(NV4097_SET_TEXTURE_CONTROL1, 0xAAE4u);
    m(NV4097_SET_TEXTURE_CONTROL3, pitch);
    m(NV4097_SET_TEXTURE_FORMAT, 1u | (cube ? 4u : 0u) | 8u | (2u << 4) | (fmt << 8) | (1u << 16));
    m(NV4097_SET_TEXTURE_IMAGE_RECT, (w << 16) | h);
    m(NV4097_SET_TEXTURE_CONTROL0, 0x80000000u);
}
static void draw(u32 at, u32 n, u32 fp)
{
    static const u32 attr[3] = { 0, 3, 8 };
    for (u32 i = 0; i < 3; i++) {
        m(NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + attr[i] * 4, 0x80000000u | (at + i * 16));
        m(NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + attr[i] * 4, 2u | (4u << 4) | ((u32)sizeof(V) << 8));
    }
    m(NV4097_SET_SHADER_PROGRAM, FP_AT(fp) | 2u);
    m(NV4097_SET_SHADER_CONTROL, CELL_GCM_SHADER_CONTROL_32_BITS_EXPORTS);
    m(NV4097_SET_BEGIN_END, 5);
    m(NV4097_DRAW_ARRAYS, (n - 1u) << 24);
    m(NV4097_SET_BEGIN_END, 0);
}
/* bits: 0xF0 the colour, 1 the depth, 2 the stencil value */
static void clear(u32 argb, u32 zs, u32 bits)
{
    m(NV4097_SET_COLOR_CLEAR_VALUE, argb);
    m(NV4097_SET_ZSTENCIL_CLEAR_VALUE, zs);
    m(NV4097_CLEAR_SURFACE, bits);
}
static void bench_present(void) { rsx_d3d12_backend_present(); wait_for_gpu_required(); }

/* The backend ends the process when it finds a fault of its own. */
static void bench_gave_up(int number)
{
    (void)number;
    fputs("FAIL: the backend gave up, see the line before\n", stderr);
    _exit(3);
}
/* Guest memory, the backend on a display of w x h, the programs. */
static void bench_start(u32 w, u32 h)
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    signal(SIGABRT, bench_gave_up);
    vm_base = (uint8_t*)VirtualAlloc(NULL, 0x100000000ull, MEM_RESERVE, PAGE_NOACCESS);
    if (!vm_base || !VirtualAlloc(vm_base + IO, 0x08000000, MEM_COMMIT, PAGE_READWRITE) ||
        !VirtualAlloc(vm_base + LOCAL, 0x08000000, MEM_COMMIT, PAGE_READWRITE)) exit(3);
    rsx_state_init(&g_st);
    if (rsx_d3d12_backend_init(w, h, "bench")) { fprintf(stderr, "bench: no backend\n"); exit(4); }
    g_st.viewport_scale[2] = 1.0f; g_st.viewport_offset[2] = 0.0f;   /* clip z is the depth */
    programs();
}
#endif

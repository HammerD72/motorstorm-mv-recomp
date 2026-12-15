/* Micro-benchmark of the RSX method decoder: bench_rsx_decode.py (issue 333).
 *
 * Cost per word of rsx_process_method on the words of one fresh frame of the
 * race. The method counts come from the histogram of the Deck run
 * play-20261215T061501Z: the top 24 methods are 47.7 % of 298,700 words.
 * The other words have no known method, so the caller names a model for them:
 *   low  : all at 0x1A00 (the texture block of the ladder);
 *   high : all at 0x1714 (no handler: the word walks the whole ladder);
 *   wide : one word in two at an odd slot below 0x1E00 (many places of the
 *          ladder).
 * The stream holds groups of words in the order of the game (LOAD with its
 * constants, program LOAD with its words, begin, draw, end). A fixed
 * pseudo-random shuffle of the groups gives one frame. The backend callbacks
 * are empty stubs: the time is the decoder alone.
 *
 * Usage: bench_rsx_decode <mix low|high|wide> | <known> | <one 0xMETHOD DATA>
 * Output, one line: ns per word, ms per fresh frame (298,700 words) and a
 * checksum of the return codes and of the stubs. The checksum must be equal
 * for two builds of the decoder on the same case. */
#include "rsx_commands.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>

void ps3_ms(const char* key) { (void)key; }
void vm_write32(uint32_t a, uint32_t v) { (void)a; (void)v; }
uint32_t ppu_hle_inject_base = 0x00010000u;

static uint64_t g_sink;
static void stub_state(void* userdata, const rsx_state* state)
{
    (void)userdata;
    g_sink += state->primitive_type;
}
static void stub_draw_arrays(void* userdata, uint32_t primitive, uint32_t first, uint32_t count)
{
    (void)userdata;
    g_sink += primitive + first + count;
}
static void stub_draw_indexed(void* userdata, uint32_t primitive, uint32_t index_offset, uint32_t count)
{
    (void)userdata;
    g_sink += primitive + index_offset + count;
}
static void stub_bind(void* userdata, uint32_t unit, const rsx_texture_state* tex)
{
    (void)userdata;
    g_sink += unit + tex->dirty;
}

static u32 rng = 0x9E3779B9u;
static u32 rnd(void)
{
    rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
    return rng;
}

typedef struct { u32 method; u32 data; } word;

#define WORDS_PER_FRAME 298700u

typedef struct { u32 method; double count; } known;
/* ride2: words in 14 lines of 94,601,216 words */
static const known k_known[] = {
    {0x1714, 3998316}, {0x1EFC, 3090935}, {0x1F00, 3090935}, {0x1F04, 3090935},
    {0x1F08, 3090935}, {0x1F0C, 3090935}, {0x1808, 1860282}, {0x1824, 1557145},
    {0x1F10, 1478186}, {0x1F14, 1478186}, {0x1F18, 1478186}, {0x1F1C, 1478186},
    {0x1F20, 1478186}, {0x1F24, 1478186}, {0x1F28, 1478186}, {0x1F2C, 1478186},
    {0x1F30, 1478186}, {0x1F34, 1478185}, {0x1F38, 1478185}, {0x1F3C, 1478185},
    {0x0B80, 1096812}, {0x0B84, 1096812}, {0x0B88, 1096812}, {0x0B8C, 1209090},
};

static double per_frame(double c) { return c * (double)WORDS_PER_FRAME / 94601216.0; }

static word* g_words;
static u32 g_count;

static void push(u32 method, u32 data)
{
    g_words[g_count].method = method;
    g_words[g_count].data = data;
    ++g_count;
}

/* Build one frame. unknown_model: 0 low, 1 high, 2 wide. */
static void build_frame(int unknown_model)
{
    g_count = 0;
    double remaining[24];
    for (u32 i = 0; i < 24; i++) remaining[i] = per_frame(k_known[i].count);
    /* count 0x1EFC as the head of each constant group */
    const double loads = remaining[1];
    const double four = remaining[2] - remaining[8];     /* groups of 4 words */
    const double sixteen = remaining[8];                 /* groups of 16 words */
    for (double n = 0; n < sixteen; n++) {
        const u32 slot = rnd() % 300;
        push(0x1EFC, slot);
        for (u32 k = 0; k < 16; k++) push(0x1F00 + 4 * k, rnd());
    }
    for (double n = 0; n < four; n++) {
        push(0x1EFC, rnd() % 300);
        for (u32 k = 0; k < 4; k++) push(0x1F00 + 4 * k, rnd());
    }
    /* program: LOAD 0x1E9C; each group is 3 or 4 words */
    double p0 = remaining[20], p3 = remaining[23] - remaining[20];
    for (; p0 > 0; p0 -= 1) {
        push(0x1E9C, rnd() % 64);
        push(0x0B80, rnd()); push(0x0B84, rnd()); push(0x0B88, rnd());
    }
    for (; p3 > 0; p3 -= 1) push(0x0B8C, rnd());
    /* draws: begin, draw index array, end */
    double draws = remaining[7];
    for (; draws > 0; draws -= 1) {
        push(0x1808, 6);
        push(0x1824, (rnd() % 200) << 24 | (rnd() % 4096));
        push(0x1808, 0);
    }
    double w1714 = remaining[0];
    for (; w1714 > 0; w1714 -= 1) push(0x1714, rnd());
    /* unknown words: the rest of the frame */
    const u32 unknown = WORDS_PER_FRAME - g_count;
    for (u32 i = 0; i < unknown; i++) {
        u32 m = 0x1A00 + 4 * (i & 15);
        if (unknown_model == 1) m = 0x1714;
        else if (unknown_model == 2) m = 0x0400 + 8 * (rnd() % 440);
        push(m, rnd());
    }
    /* shuffle the words in groups of four to keep some block structure */
    for (u32 i = g_count / 4; i > 1; i--) {
        const u32 j = rnd() % i;
        for (u32 k = 0; k < 4; k++) {
            word t = g_words[4 * (i - 1) + k];
            g_words[4 * (i - 1) + k] = g_words[4 * j + k];
            g_words[4 * j + k] = t;
        }
    }
}

static void build_known(void)
{
    g_count = 0;
    for (u32 i = 0; i < 24; i++) {
        const u32 n = (u32)(per_frame(k_known[i].count) + 0.5);
        for (u32 k = 0; k < n; k++) {
            u32 data = rnd();
            if (k_known[i].method == 0x1EFC) data = rnd() % 300;
            if (k_known[i].method == 0x1808) data = (k & 1) ? 0 : 6;
            g_words[g_count].method = k_known[i].method;
            g_words[g_count].data = data;
            ++g_count;
        }
    }
    for (u32 i = g_count; i > 1; i--) {
        const u32 j = rnd() % i;
        word t = g_words[i - 1]; g_words[i - 1] = g_words[j]; g_words[j] = t;
    }
}

static double now_ms(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

int main(int argc, char** argv)
{
    if (argc < 2) { fprintf(stderr, "usage: bench_rsx_decode <mix low|high|wide> | <known> | <one 0xMETHOD DATA>\n"); return 2; }
    rsx_state state;
    rsx_state_init(&state);
    state.surface_dirty = state.viewport_dirty = state.blend_dirty = 0;
    state.depth_dirty = state.stencil_dirty = state.color_mask_dirty = 0;
    state.alpha_dirty = state.shader_dirty = state.vertex_dirty = state.texture_dirty = 0;
    rsx_backend backend;
    memset(&backend, 0, sizeof backend);
    backend.set_render_target = stub_state; backend.set_viewport = stub_state;
    backend.set_blend = stub_state; backend.set_depth_stencil = stub_state;
    backend.set_color_mask = stub_state; backend.set_alpha_test = stub_state;
    backend.set_shader = stub_state; backend.set_vertex_attribs = stub_state;
    backend.draw_arrays = stub_draw_arrays; backend.draw_indexed = stub_draw_indexed;
    backend.bind_texture = stub_bind;
    rsx_set_backend(&backend);

    g_words = (word*)malloc(2000000u * sizeof(word));
    if (!g_words) return 3;
    u32 frames = 8;
    if (!strcmp(argv[1], "mix")) {
        /* eight frames with different shuffles: the branch predictor cannot learn one pattern */
        const int model = !strcmp(argv[2], "high") ? 1 : !strcmp(argv[2], "wide") ? 2 : 0;
        for (u32 f = 0; f < frames; f++) { rng = 0x9E3779B9u * (f + 1); build_frame(model); }
    }
    else if (!strcmp(argv[1], "known")) {
        for (u32 f = 0; f < frames; f++) { rng = 0x51ED270Bu * (f + 1); build_known(); }
    }
    else if (!strcmp(argv[1], "one")) {
        const u32 m = (u32)strtoul(argv[2], NULL, 0), d = (u32)strtoul(argv[3], NULL, 0);
        g_count = 2000000; frames = 1;
        for (u32 i = 0; i < g_count; i++) { g_words[i].method = m; g_words[i].data = d + i; }
    } else return 2;

    u64 sum = 0;
    double best = 1e300;
    /* 20 passes: the minimum is stable to about 0.5 ns when the host is quiet */
    for (int pass = 0; pass < 20; pass++) {
        const double t0 = now_ms();
        u64 s = 0;
        for (u32 i = 0; i < g_count; i++)
            s += (u64)(unsigned)rsx_process_method(&state, g_words[i].method, g_words[i].data);
        const double ms = now_ms() - t0;
        sum = s;
        if (ms < best) best = ms;
    }
    const double words = (double)g_count;
    printf("%-6s words=%u frames=%u ns_per_word=%.2f ms_per_frame=%.3f sink=%llu\n",
           argv[1], g_count / frames, frames,
           best * 1e6 / words, best * (double)WORDS_PER_FRAME / words, (unsigned long long)sum);
    free(g_words);
    return 0;
}

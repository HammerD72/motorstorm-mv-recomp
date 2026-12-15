/* rsx_process_method with the decode table against the ladder alone (issue 333).
 *
 * RSX_DECODE_TABLE=0 keeps every slot of the table at K_LADDER: the ladder of
 * the function runs alone. RSX_DECODE_TABLE=1 builds the table, and a word that
 * reaches the end of the ladder trains its slot to K_NONE.
 *
 * slots: for each method slot and each data value, the state bytes, the return
 * code and the log of the backend calls are equal. The table path trains the
 * slot with all data values first, then applies each data value from the
 * initial state.
 * kind: after the training pass, the slot of a rejected method is K_NONE and
 * the slot of a known method is not. The decoder source is included in this
 * unit, so the test reads the table.
 * walk: 40,000 words of a fixed random stream run on two states. The two
 * states are equal after each word.
 *
 * Output on stdout, the last line:
 *   decode-table slots=8192 none=<n> mismatches=<n> walk=<n> */
#include "rsx_commands.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SLOTS 8192   /* 13-bit methods divided by four */

static char g_log[1 << 15];
static size_t g_len;

static void add(const char* name, unsigned long long a, unsigned long long b, unsigned long long c)
{
    const int n = snprintf(g_log + g_len, sizeof g_log - g_len, "%s %llu %llu %llu;", name, a, b, c);
    if (n > 0) g_len += (size_t)n;
}

#define STATE_FN(fn) static void fn(void* userdata, const rsx_state* state) \
    { (void)userdata; (void)state; add(#fn, 0, 0, 0); }
static void b_shutdown(void* userdata) { (void)userdata; add("shutdown", 0, 0, 0); }
static void b_begin_frame(void* userdata) { (void)userdata; add("begin_frame", 0, 0, 0); }
static void b_end_frame(void* userdata) { (void)userdata; add("end_frame", 0, 0, 0); }
STATE_FN(b_set_render_target)
STATE_FN(b_set_viewport)
STATE_FN(b_set_blend)
STATE_FN(b_set_depth_stencil)
STATE_FN(b_set_color_mask)
STATE_FN(b_set_alpha_test)
STATE_FN(b_set_shader)
STATE_FN(b_set_vertex_attribs)
static int b_init(void* userdata, u32 width, u32 height) { (void)userdata; add("init", width, height, 0); return 0; }
static void b_present(void* userdata, u32 buffer_id) { (void)userdata; add("present", buffer_id, 0, 0); }
static void b_clear(void* userdata, u32 flags, u32 color, float depth, u8 stencil)
{
    (void)userdata;
    add("clear", flags, color, ((unsigned long long)(u32)depth << 8) | stencil);
}
static void b_draw_arrays(void* userdata, u32 primitive, u32 first, u32 count)
{
    (void)userdata; add("draw_arrays", primitive, first, count);
}
static void b_draw_indexed(void* userdata, u32 primitive, u32 index_offset, u32 count)
{
    (void)userdata; add("draw_indexed", primitive, index_offset, count);
}
static void b_bind_texture(void* userdata, u32 unit, const rsx_texture_state* tex)
{
    (void)userdata; (void)tex; add("bind_texture", unit, 0, 0);
}

static const rsx_backend g_backend = {
    .init = b_init, .shutdown = b_shutdown, .begin_frame = b_begin_frame, .end_frame = b_end_frame,
    .present = b_present, .set_render_target = b_set_render_target, .set_viewport = b_set_viewport,
    .set_blend = b_set_blend, .set_depth_stencil = b_set_depth_stencil, .set_color_mask = b_set_color_mask,
    .set_alpha_test = b_set_alpha_test, .set_shader = b_set_shader, .set_vertex_attribs = b_set_vertex_attribs,
    .clear = b_clear, .draw_arrays = b_draw_arrays, .draw_indexed = b_draw_indexed, .bind_texture = b_bind_texture,
};

void ps3_ms(const char* key)
{
    unsigned long long hash = 5381;
    while (*key) hash = hash * 33u + (unsigned char)*key++;
    add("ms", hash, 0, 0);
}

void vm_write32(uint32_t address, uint32_t value) { add("vm_write32", address, value, 0); }
/* The cellGcmSys.c unit defines it; the decoder reads it. */
uint32_t ppu_hle_inject_base = 0x20000000u;

static const u32 k_data[] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 0xFF, 0x100, 0x1000, 0xFFFF, 0x10000, 0xFFFFFF, 0x7FFFFFFF,
    0x80000000u, 0xBF800000u, 0xC0000000u, 0xC7800000u, 0x3F000000u, 0x3F800000u, 0x40490FDBu,
    0x7F800000u, 0x7FC00000u, 0x80100000u, 0xFF800000u, 0xFFFFFFFFu, 0x01000100u, 0x00040302u, 0x00000186u,
};
#define K_DATA ((int)(sizeof k_data / sizeof k_data[0]))

static const u32 k_hot[] = {
    0x1EFC, 0x1F00, 0x1F10, 0x1F38, 0x1E9C, 0x0B80, 0x0B8C, 0x1808, 0x1814, 0x1824, 0x1714, 0x1A00,
    0x1900, 0x1880, 0x1C00, 0x1740, 0x1680, 0x1D6C, 0x0050, 0x1FC0,
};
#define K_HOT ((u32)(sizeof k_hot / sizeof k_hot[0]))

static rsx_state g_pristine, g_a, g_b;
static rsx_state g_ref_state[K_DATA];
static int g_ref_step[K_DATA];
static int g_ref_ret[K_DATA];
static size_t g_ref_len[K_DATA];
static char g_ref_log[K_DATA][4096];
static unsigned long long g_mismatch, g_bad_slots, g_walk, g_words;
static int states_equal(const rsx_state* a, int touched_a, const rsx_state* b, int touched_b);

/* One word through the ladder alone (g_a) and through the table (g_b), from
 * equal states. The walk stops at the first word that makes them differ only
 * in the report: every later word is compared too. */
static void compare_word(u32 i, u32 method, u32 data)
{
    const u64 epoch_a = g_a.vp_ucode_epoch, epoch_b = g_b.vp_ucode_epoch;
    g_len = 0;
    const int ra = rsx_process_method(&g_a, method, data);
    const size_t len = g_len;
    char log_a[4096];
    memcpy(log_a, g_log, len + 1);
    g_len = 0;
    const int rb = rsx_process_method(&g_b, method, data);
    if (ra != rb || g_len != len || memcmp(g_log, log_a, g_len) != 0 ||
        !states_equal(&g_a, g_a.vp_ucode_epoch != epoch_a, &g_b, g_b.vp_ucode_epoch != epoch_b)) {
        g_walk++;
        if (g_walk <= 8)
            fprintf(stderr, "FAIL walk word=%u method=0x%04X data=0x%08X ref=%d table=%d\n",
                    i, method, data, ra, rb);
    }
    g_words++;
}

/* vp_ucode_epoch is a static counter of the decoder: one step per vertex
 * program word. The two paths run one after the other, so the absolute values
 * differ. A word either touches the field or leaves it: compare that, then
 * the rest of the state. */
static int states_equal(const rsx_state* a, int touched_a, const rsx_state* b, int touched_b)
{
    if (touched_a != touched_b) return 0;
    rsx_state x = *a, y = *b;
    x.vp_ucode_epoch = y.vp_ucode_epoch = 0;
    return memcmp(&x, &y, sizeof x) == 0;
}

static void switch_table(int on)
{
#ifdef _WIN32
    _putenv_s("RSX_DECODE_TABLE", on ? "1" : "0");
#else
    setenv("RSX_DECODE_TABLE", on ? "1" : "0", 1);
#endif
}

/* With the table off no slot is set: a word walks the ladder alone. */
static void require_table_off(void)
{
    unsigned long long filled = 0;
    for (u32 i = 0; i < RSX_METHOD_SLOTS; i++) filled += s_kind[i] != K_LADDER;
    if (filled) {
        fprintf(stderr, "FAIL off-table-filled=%llu\n", filled);
        exit(1);
    }
}

static void fail(u32 method, u32 data, int ref, int table, size_t ref_len)
{
    g_mismatch++;
    if (g_mismatch <= 8)
        fprintf(stderr, "FAIL method=0x%04X data=0x%08X ref=%d table=%d log %zu of %zu\n",
                method, data, ref, table, g_len, ref_len);
}

int main(int argc, char** argv)
{
    unsigned long long none = 0;
    rsx_set_backend((rsx_backend*)&g_backend);
    switch_table(0);
    rsx_state_init(&g_pristine);
    require_table_off();

    if (argc > 1) {                  /* trace: one unknown word, then the hot method after it */
        switch_table(1);
        rsx_state_init(&g_b);
        g_len = 0;
        const int r1 = rsx_process_method(&g_b, 0x1EF8, 1);
        g_len = 0;
        const int r2 = rsx_process_method(&g_b, 0x1EFC, 5);
        printf("TRACE pred ret=%d load ret=%d transform_constant_load=%u log=%zu\n",
               r1, r2, g_b.transform_constant_load, g_len);
        return 0;
    }

    /* slots */
    for (u32 method = 0; method < SLOTS * 4u; method += 4u) {
        int all_none = 1;
        switch_table(0);
        rsx_state_init(&g_a);           /* the ladder alone: the table is zero */
        require_table_off();
        for (int d = 0; d < K_DATA; d++) {
            memcpy(&g_a, &g_pristine, sizeof g_a);
            g_len = 0;
            g_ref_ret[d] = rsx_process_method(&g_a, method, k_data[d]);
            if (g_ref_ret[d] >= 0) all_none = 0;
            g_ref_len[d] = g_len;
            memcpy(g_ref_log[d], g_log, g_len + 1);
            memcpy(&g_ref_state[d], &g_a, sizeof g_a);
            g_ref_step[d] = g_a.vp_ucode_epoch != g_pristine.vp_ucode_epoch;
        }
        none += (unsigned long long)all_none;
        switch_table(1);
        rsx_state_init(&g_b);           /* the table is built: a word that reaches the end trains its slot */
        for (int d = 0; d < K_DATA; d++) rsx_process_method(&g_b, method, k_data[d]);
        if (s_decode_table) {
            /* A helper or the end of the ladder rejected the method (all_none),
             * or a block of the ladder took it. Only the first trains the slot. */
            const int trained = s_kind[method >> 2] == K_NONE;
            if (trained != all_none) {
                g_mismatch++;
                if (g_mismatch <= 8)
                    fprintf(stderr, "FAIL kind method=0x%04X trained=%d rejected=%d\n", method, trained, all_none);
            }
        }
        const unsigned long long before = g_mismatch;
        for (int d = 0; d < K_DATA; d++) {
            memcpy(&g_b, &g_pristine, sizeof g_b);
            g_len = 0;
            const int r = rsx_process_method(&g_b, method, k_data[d]);
            if (r != g_ref_ret[d] || g_len != g_ref_len[d] ||
                memcmp(g_log, g_ref_log[d], g_len) != 0 ||
                !states_equal(&g_ref_state[d], g_ref_step[d], &g_b, g_b.vp_ucode_epoch != g_pristine.vp_ucode_epoch))
                fail(method, k_data[d], g_ref_ret[d], r, g_ref_len[d]);
        }
        if (g_mismatch != before && ++g_bad_slots <= 48)
            fprintf(stderr, "SLOT 0x%04X mismatches=%llu\n", method, g_mismatch - before);
    }

    /* walk */
    switch_table(0);
    rsx_state_init(&g_a);
    require_table_off();
    switch_table(1);
    rsx_state_init(&g_b);
    u32 rng = 0x91E10DA5u;
    for (u32 i = 0; i < 40000u; i++) {
        rng = rng * 1664525u + 1013904223u;
        const u32 method = (rng & 1u) ? ((rng >> 9) & (SLOTS - 1u)) * 4u
                                      : k_hot[(rng >> 9) % K_HOT];
        rng = rng * 1664525u + 1013904223u;
        const u32 data = (rng & 3u) ? k_data[(rng >> 12) % (unsigned)K_DATA] : rng;
        compare_word(i, method, data);
    }
    /* Only the slot of a word that reaches the end is trained. Feed the slot
     * before each hot method (it trains its slot, or it is a known word), then
     * compare the hot method without a new init. */
    for (u32 h = 0; h < K_HOT; h++) {
        for (int d = 0; d < 4; d++) {
            compare_word(40000u + h * 8u + (u32)d, k_hot[h] - 4u, k_data[d]);
            compare_word(40004u + h * 8u + (u32)d, k_hot[h], k_data[d]);
        }
    }
    printf("decode-table slots=%u none=%llu mismatches=%llu walk=%llu words=%llu\n",
           SLOTS, none, g_mismatch, g_walk, g_words);
    return (g_mismatch || g_walk) ? 1 : 0;
}

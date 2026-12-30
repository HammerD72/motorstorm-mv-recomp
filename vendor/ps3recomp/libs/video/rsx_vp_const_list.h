/* The registers of the vertex constant bank that a vertex program reads, as a
 * short list of runs.
 *
 * Each draw record needs the vertex constants of its moment in a slot of the
 * upload heap. The bank has 512 registers of 16 bytes. MotorStorm writes up to
 * register 482, so a new record copied 7,728 bytes into memory that the
 * processor cannot cache, and compared the bank with that of the record before
 * by a walk over the write marks of all registers. Its vertex programs read 11
 * registers (the middle of 142 programs; the most is 37).
 *
 * The list comes from the HLSL text that is compiled. The compiler can only
 * drop reads, so the list can hold too many registers, never too few. A read
 * with an address register, vp_c[(N + aK.x) & 511u], can reach each register:
 * such a program has no list and uses the whole bank as before.
 *
 * Text and memory only: no D3D12, no Win32. */
#ifndef RSX_VP_CONST_LIST_H
#define RSX_VP_CONST_LIST_H
#include <stdint.h>
#include <string.h>

#define RSX_CONST_BANK 512u         /* RSX_MAX_VERTEX_CONSTANTS */
#define RSX_CONST_WORDS (RSX_CONST_BANK / 32u)
#define RSX_CONST_RUNS 16u          /* a program with more runs or registers uses the whole bank */
#define RSX_CONST_MOST 128u
#define RSX_CONST_GAP 3u            /* so many registers between two runs cost less than another run */

typedef struct { uint32_t bit[RSX_CONST_WORDS]; } rsx_const_marks;     /* one bit for each register */
typedef struct { uint16_t first, count; } rsx_const_run;
typedef struct {
    uint16_t whole;                 /* 1: no list, the program can read each register */
    uint16_t runs;
    uint32_t registers;             /* of all runs */
    rsx_const_run run[RSX_CONST_RUNS];   /* by register number, never next to each other */
} rsx_const_list;

/* Marks each register that the text reads. The declaration `float4 vp_c[512];`
 * is outside of the bank and counts for nothing. Returns 0 when the text has a
 * read that is no plain number: then the marks mean nothing. */
static int rsx_const_marks_of(const char* hlsl, rsx_const_marks* out)
{
    memset(out, 0, sizeof *out);
    for (const char* p = hlsl; (p = strstr(p, "vp_c[")) != NULL;) {
        uint32_t index = 0, digits = 0;
        for (p += 5; *p >= '0' && *p <= '9' && digits < 6u; p++, digits++) index = index * 10u + (uint32_t)(*p - '0');
        if (!digits || *p != ']') return 0;
        if (index < RSX_CONST_BANK) out->bit[index / 32u] |= 1u << (index % 32u);
    }
    return 1;
}

/* The list for the registers of a or b. */
static void rsx_const_list_make(rsx_const_list* out, const rsx_const_marks* a, const rsx_const_marks* b)
{
    memset(out, 0, sizeof *out);
    uint32_t end = 0;               /* one past the last register of the last run */
    for (uint32_t c = 0; c < RSX_CONST_BANK; c++) {
        if (!((a->bit[c / 32u] | b->bit[c / 32u]) >> (c % 32u) & 1u)) continue;
        if (!out->runs || c > end + RSX_CONST_GAP) {
            if (out->runs == RSX_CONST_RUNS) { out->whole = 1; return; }
            out->run[out->runs].first = (uint16_t)c;
            out->run[out->runs++].count = 0;
        }
        rsx_const_run* r = &out->run[out->runs - 1u];
        out->registers += c + 1u - r->first - r->count;
        r->count = (uint16_t)(c + 1u - r->first);
        end = c + 1u;
    }
    if (out->registers > RSX_CONST_MOST) out->whole = 1;
}

/* One register. The size is fixed, so this is a load and a store and no call. */
static inline void rsx_const_copy(void* to, const void* from) { memcpy(to, from, 16); }

/* Copies the runs of the bank to their places in the slot, and one behind the
 * other into keep: that copy is in normal memory. slot may be NULL. */
static void rsx_const_list_store(const rsx_const_list* list, const void* bank, void* slot, void* keep)
{
    unsigned char* k = (unsigned char*)keep;
    for (uint32_t i = 0; i < list->runs; i++) {
        const unsigned char* from = (const unsigned char*)bank + (size_t)list->run[i].first * 16u;
        const unsigned char* const end = from + (size_t)list->run[i].count * 16u;
        if (slot) {
            unsigned char* to = (unsigned char*)slot + (size_t)list->run[i].first * 16u;
            for (; from != end; from += 16, to += 16, k += 16) { rsx_const_copy(to, from); rsx_const_copy(k, from); }
        } else for (; from != end; from += 16, k += 16) rsx_const_copy(k, from);
    }
}

/* 1 when each register of the list has the bytes that rsx_const_list_store put
 * into keep. It stops at the first run that differs. */
static int rsx_const_list_equal(const rsx_const_list* list, const void* bank, const void* keep)
{
    const unsigned char* k = (const unsigned char*)keep;
    for (uint32_t i = 0; i < list->runs; i++) {
        const unsigned char* from = (const unsigned char*)bank + (size_t)list->run[i].first * 16u;
        const unsigned char* const end = from + (size_t)list->run[i].count * 16u;
        uint64_t differs = 0;
        for (; from != end; from += 16, k += 16) {
            uint64_t a[2], b[2];
            memcpy(a, from, 16); memcpy(b, k, 16);
            differs |= (a[0] ^ b[0]) | (a[1] ^ b[1]);
        }
        if (differs) return 0;
    }
    return 1;
}
#endif

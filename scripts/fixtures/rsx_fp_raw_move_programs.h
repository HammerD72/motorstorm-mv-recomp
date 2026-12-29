/* Instruction words of the register-copy programs. Shared by the text check
 * (rsx_fp_raw_move.c) and the GPU check (rsx_fp_raw_move_gpu.cpp). */
#ifndef RSX_FP_RAW_MOVE_PROGRAMS_H
#define RSX_FP_RAW_MOVE_PROGRAMS_H

#include "rsx_fp_decompiler.h"

/* One big-endian instruction word in the little-endian guest memory. */
static void raw_move_word(u8 *p, u32 v) {
    v = (v << 16) | (v >> 16);
    p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v;
}

enum { RAW_MOVE_END = 1, RAW_MOVE_XYZW = 0xE4, RAW_MOVE_XXXX = 0,
       RAW_MOVE_ALWAYS = 7 << 18, RAW_MOVE_GT = 1 << 20 };

/* Destination word of an instruction: H register i or R register i, with its
 * write mask. */
static u32 raw_move_half(u32 i, u32 mask) { return (i << 1) | (1u << 7) | (mask << 9); }
static u32 raw_move_full(u32 i, u32 mask) { return (i << 1) | (mask << 9); }

/* One MOV that writes `dst`, reading `src` with swizzle `swz`. The other two
 * words of the instruction stay 0. */
static void raw_move_mov(u8 **p, u32 dst, u32 src, u32 swz, u32 exec) {
    raw_move_word(*p, (1u << 24) | (4u << 13) | dst);
    raw_move_word(*p + 4, src | (swz << 9) | exec);
    *p += 16;
}

typedef struct {
    u8 code[80];
    u32 instructions;
    unsigned dst;      /* R register that receives the copy */
    char lane;         /* its copied component */
    const char *swz;   /* swizzle of the copy */
    const char *view;  /* component of h[2 * dst] that holds the low half */
} raw_move_program;

/* Every program writes the low half of a lane, copies the lane while its high
 * half is still 0 (a denormal when read as one float) and reads the low half
 * back. TC0.x, .y are the halves, TC0.z the predicate.
 * 0: MOV R0.x, R0 onto itself      1: MOV R1.x, R0
 * 2: MOV R1.y, R0.x                3: MOV R0.x when GT.z, R0 */
static raw_move_program raw_move_build(unsigned mode) {
    raw_move_program program;
    u8 *p = program.code;
    const u32 tc0 = 1u, r0 = 0u, r0h = 1u << 8, mask_z = 4u << 9;
    unsigned dst = 0, lane = 0;
    memset(&program, 0, sizeof program);
    if (mode == 3)
        raw_move_mov(&p, (1u << 30) | (1u << 8) | mask_z, tc0, RAW_MOVE_XYZW,
                     RAW_MOVE_ALWAYS);                                 /* MOVC RC.z, TC0 */
    raw_move_mov(&p, raw_move_half(0, 1), tc0, RAW_MOVE_XYZW,
                 RAW_MOVE_ALWAYS);                                     /* MOV H0.x, TC0 */
    if (mode == 0)
        raw_move_mov(&p, raw_move_full(0, 1), r0, RAW_MOVE_XYZW,
                     RAW_MOVE_ALWAYS);                                 /* MOV R0.x, R0 */
    if (mode == 1) {
        dst = 1;
        raw_move_mov(&p, raw_move_full(1, 1), r0, RAW_MOVE_XYZW,
                     RAW_MOVE_ALWAYS);                                 /* MOV R1.x, R0 */
    }
    if (mode == 2) {
        dst = 1; lane = 1;
        raw_move_mov(&p, raw_move_full(1, 2), r0, RAW_MOVE_XXXX,
                     RAW_MOVE_ALWAYS);                                 /* MOV R1.y, R0.x */
    }
    if (mode == 3)
        raw_move_mov(&p, raw_move_full(0, 1), r0, RAW_MOVE_XYZW,
                     RAW_MOVE_GT | (0xAAu << 21));                     /* MOV R0.x (GT.z), R0 */
    if (mode == 0 || mode == 3)
        raw_move_mov(&p, raw_move_half(0, 2), tc0, RAW_MOVE_XYZW,
                     RAW_MOVE_ALWAYS);                                 /* MOV H0.y, TC0 */
    raw_move_mov(&p, raw_move_half(8, 1) | RAW_MOVE_END, r0h, RAW_MOVE_XXXX,
                 RAW_MOVE_ALWAYS);                                     /* MOV H8.x, H0.x */
    program.instructions = (u32)(p - program.code) / 16;
    program.dst = dst;
    program.lane = "xy"[lane];
    program.swz = mode == 2 ? "xxxx" : "xyzw";
    program.view = lane ? "z" : "x";
    return program;
}

#endif

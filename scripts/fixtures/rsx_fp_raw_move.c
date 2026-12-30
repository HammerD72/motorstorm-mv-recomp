/* Register copies of a half-filled lane, as text from the production fragment
 * decompiler. Checks 0 to 3 are the programs of the GPU check
 * (rsx_fp_raw_move_gpu.cpp): each copies the raw bits of its lane, and the
 * packed view of the lane follows. Checks 4 to 15 show that every other
 * instruction keeps its float form. --plain <n> prints the HLSL of check n. */
#include "rsx_fp_decompiler.h"
#include "rsx_fp_raw_move_programs.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MOV (1u << 24)
#define ADD (3u << 24)
#define END 1u
#define X (1u << 9)
#define XY (3u << 9)
#define XYZW (0xFu << 9)
#define SWZ (0xE4u << 9)
#define XXXX 0u
#define SATURATE (1u << 31)
#define NEGATE (1u << 17)
#define ABS (1u << 29)
#define SCALE_HALF (5u << 28)
#define EXEC (7u << 18)
#define RD(n) ((n) << 1)                 /* destination: R n */
#define HD(n) (((n) << 1) | (1u << 7))   /* destination: H n */
#define RS(n) ((n) << 2)                 /* source: R n (register type TEMP) */
#define HS(n) (((n) << 2) | (1u << 8))   /* source: H n (register type TEMP) */
#define COL0 1u                          /* source: COL0 (register type INPUT) */
#define C0 2u                            /* source: c[0] (register type CONST) */

static char hlsl[65536];
static unsigned checks, failures;

static void instruction(u8 *code, u32 w0, u32 w1, u32 w2, u32 w3) {
    raw_move_word(code, w0);
    raw_move_word(code + 4, w1);
    raw_move_word(code + 8, w2);
    raw_move_word(code + 12, w3);
}

/* The code of check n. Returns the number of instructions. */
static u32 build(unsigned n, u8 *code) {
    memset(code, 0, 80);
    if (n < 4) {
        raw_move_program program = raw_move_build(n);
        memcpy(code, program.code, sizeof program.code);
        return program.instructions;
    }
    switch (n) {
    case 4:  /* ADD R2, R0, R0 */
        instruction(code, ADD | XYZW | RD(2) | END, RS(0) | SWZ | EXEC,
                    RS(0) | SWZ | EXEC, RS(0) | SWZ | EXEC);
        return 1;
    case 5:  /* MOV R2, -R0 */
        instruction(code, MOV | XYZW | RD(2) | END, RS(0) | SWZ | EXEC | NEGATE, 0, 0);
        return 1;
    case 6:  /* MOV R2, |R0| */
        instruction(code, MOV | XYZW | RD(2) | END, RS(0) | SWZ | EXEC | ABS, 0, 0);
        return 1;
    case 7:  /* MOV R2, R0, saturated */
        instruction(code, MOV | XYZW | RD(2) | END | SATURATE, RS(0) | SWZ | EXEC, 0, 0);
        return 1;
    case 8:  /* MOV R2, R0 / 2 (result scale in SRC1) */
        instruction(code, MOV | XYZW | RD(2) | END, RS(0) | SWZ | EXEC, SCALE_HALF, 0);
        return 1;
    case 9:  /* MOV R2, H0 */
        instruction(code, MOV | XYZW | RD(2) | END, HS(0) | SWZ | EXEC, 0, 0);
        return 1;
    case 10:  /* MOV H8.x, R0 */
        instruction(code, MOV | X | HD(8) | END, RS(0) | SWZ | EXEC, 0, 0);
        return 1;
    case 11:  /* MOV R2, COL0 */
        instruction(code, MOV | XYZW | RD(2) | END, COL0 | SWZ | EXEC, 0, 0);
        return 1;
    case 12:  /* MOV R2, c[0] */
        instruction(code, MOV | XYZW | RD(2) | END, C0 | SWZ | EXEC, 0, 0);
        return 1;
    case 13:  /* MOV R2.xy, R0 */
        instruction(code, MOV | XY | RD(2) | END, RS(0) | SWZ | EXEC, 0, 0);
        return 1;
    case 14:  /* MOV R1.x, R0; MOV R2.x, R1 */
        instruction(code, MOV | X | RD(1), RS(0) | SWZ | EXEC, 0, 0);
        instruction(code + 16, MOV | X | RD(2) | END, RS(1) | SWZ | EXEC, 0, 0);
        return 2;
    default:  /* MOV R2, R0.xxxx */
        instruction(code, MOV | XYZW | RD(2) | END, RS(0) | XXXX | EXEC, 0, 0);
        return 1;
    }
}

static void decompile(unsigned n) {
    u8 code[80];
    const u32 instructions = build(n, code);
    assert(rsx_fp_decompile(code, sizeof code, 0x40, hlsl, sizeof hlsl) == (int)instructions);
}

static unsigned count(const char *part) {
    unsigned n = 0;
    for (const char *p = strstr(hlsl, part); p; p = strstr(p + 1, part)) ++n;
    return n;
}

/* " uint4 _b = rb[r].swz;" */
static unsigned bits(unsigned r, const char *swz) {
    char part[64];
    snprintf(part, sizeof part, " uint4 _b = rb[%u].%s;", r, swz);
    return count(part);
}

/* "rb[d].c = _b.c; r[d].c = asfloat(_b.c);" */
static unsigned raw_lane(unsigned d, char c) {
    char part[96];
    snprintf(part, sizeof part, "rb[%u].%c = _b.%c; r[%u].%c = asfloat(_b.%c);\n",
             d, c, c, d, c, c);
    return count(part);
}

/* "rb[d].c = asuint(r[d].c);" */
static unsigned float_lane(unsigned d, char c) {
    char part[64];
    snprintf(part, sizeof part, "rb[%u].%c = asuint(r[%u].%c);\n", d, c, d, c);
    return count(part);
}

/* The two packed views of a written R lane follow its bits. */
static unsigned views(unsigned d, char c) {
    const int high = c == 'z' || c == 'w', second = c == 'y' || c == 'w';
    char part[160];
    snprintf(part, sizeof part,
             "h[%u].%c = f16tof32(rb[%u].%c & 65535u);\n"
             "      h[%u].%c = f16tof32(rb[%u].%c >> 16);\n",
             d * 2 + high, "xz"[second], d, c, d * 2 + high, "yw"[second], d, c);
    return count(part);
}

/* The four lanes of R d take the float form. */
static int float_lanes(unsigned d) {
    static const char lanes[] = "xyzw";
    for (const char *c = lanes; *c; ++c)
        if (float_lane(d, *c) != 1) return 0;
    return 1;
}

static void check(const char *label, int ok) {
    ++checks;
    failures += !ok;
    printf("%s %s\n", ok ? "PASS" : "FAIL", label);
}

static void copy_check(unsigned n, const char *name) {
    raw_move_program program = raw_move_build(n);
    char label[160];
    decompile(n);
    const unsigned b = bits(0, program.swz), raw = raw_lane(program.dst, program.lane);
    const unsigned view = views(program.dst, program.lane);
    const unsigned floating = float_lane(program.dst, program.lane);
    snprintf(label, sizeof label, "%s: bits=%u raw=%u views=%u float=%u",
             name, b, raw, view, floating);
    check(label, b == 1 && raw == 1 && view == 1 && floating == 0);
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--plain")) {
        decompile((unsigned)strtoul(argv[2], NULL, 10));
        fputs(hlsl, stdout);
        return 0;
    }
    copy_check(0, "copy onto itself");
    copy_check(1, "copy to R1.x");
    copy_check(2, "swizzled copy to R1.y");
    copy_check(3, "predicated copy onto itself");

    const char *labels[] = {
        "ADD R2, R0, R0 keeps the float form", "MOV R2, -R0 keeps the float form",
        "MOV R2, |R0| keeps the float form", "MOV R2, R0 saturated keeps the float form",
        "MOV R2, R0 / 2 keeps the float form", "MOV R2, H0 keeps the float form",
        "MOV H8.x, R0 keeps the packed form", "MOV R2, COL0 keeps the float form",
        "MOV R2, c[0] keeps the float form"};
    for (unsigned n = 4; n <= 12; ++n) {
        decompile(n);
        if (n == 10)
            check(labels[n - 4], count("_b") == 0 && count("f16tof32(f32tof16(h[8].x))") == 1);
        else
            check(labels[n - 4], count("_b") == 0 && float_lanes(2));
    }

    decompile(13);
    check("MOV R2.xy, R0 copies its two lanes",
          bits(0, "xyzw") == 1 && raw_lane(2, 'x') == 1 && raw_lane(2, 'y') == 1 &&
          raw_lane(2, 'z') == 0 && raw_lane(2, 'w') == 0 &&
          float_lane(2, 'x') == 0 && float_lane(2, 'y') == 0 &&
          float_lane(2, 'z') == 0 && float_lane(2, 'w') == 0);
    decompile(14);
    check("MOV R1.x, R0; MOV R2.x, R1 copies the bits twice",
          bits(0, "xyzw") == 1 && bits(1, "xyzw") == 1 &&
          raw_lane(1, 'x') == 1 && raw_lane(2, 'x') == 1);
    decompile(15);
    check("MOV R2, R0.xxxx swizzles the bits",
          bits(0, "xxxx") == 1 && raw_lane(2, 'x') == 1 && raw_lane(2, 'y') == 1 &&
          raw_lane(2, 'z') == 1 && raw_lane(2, 'w') == 1 && float_lanes(2) == 0);

    printf("checks=%u failures=%u\n", checks, failures);
    return failures ? 1 : 0;
}

/* RSX_FP_HALF_ROUND, as text from the production fragment decompiler. The
 * program reads the switch from its environment, as the title does. --all
 * prints the HLSL of every program: the text without the switch must be the
 * text of a decompiler that does not know it. */
#include "rsx_fp_decompiler.h"
#include "rsx_fp_raw_move_programs.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define END 1u
#define CC (1u << 8)                     /* the result also goes to a condition code */
#define NO_DEST (1u << 30)
#define XYZW (0xFu << 9)
#define X (1u << 9)
#define SWZ (0xE4u << 9)
#define NEGATE (1u << 17)
#define ABS1 (1u << 18)                  /* |SRC1| */
#define EXEC (7u << 18)
#define WHEN_GT (1u << 20)
#define HD(n) (((n) << 1) | (1u << 7))   /* destination: H n */
#define RD(n) ((n) << 1)                 /* destination: R n */
#define HS(n) (((n) << 2) | (1u << 8))   /* source: H n */
#define RS(n) ((n) << 2)                 /* source: R n */
#define COL0 1u                          /* source: COL0 */
#define INPUT_COL0 (1u << 13)

enum { MOV = 1, MUL, ADD, MAD, DP3, DP4, MIN = 8, MAX, SLT, SGE, SLE, SGT, SNE, SEQ, FRC, FLR,
       TEX = 0x17, RCP = 0x1A, RSQ, EX2, LG2, LRP = 0x1F, COS = 0x22, SIN, PK2H, POW = 0x26,
       UP4UB = 0x28, TXL = 0x2F, TXB = 0x31, DP2 = 0x38, NRM, DIV, DIVSQ, LIF };

static char hlsl[65536];
static unsigned checks, failures;
static int rounds;   /* the switch: 1 = unset or 1, 0 = the lanes keep their extra bits */

static void op(u8 **p, u32 opcode, u32 dst, u32 a, u32 b, u32 c, u32 exec) {
    raw_move_word(*p, (opcode << 24) | INPUT_COL0 | dst);
    raw_move_word(*p + 4, a | SWZ | exec);
    raw_move_word(*p + 8, b | SWZ);
    raw_move_word(*p + 12, c | SWZ);
    *p += 16;
}

static void decompile(const u8 *code, const u8 *end) {
    const int n = rsx_fp_decompile(code, (u32)(end - code), 0x40, hlsl, sizeof hlsl);
    assert(n == (int)((end - code) / 16));
}

static unsigned count(const char *part) {
    unsigned n = 0;
    for (const char *p = strstr(hlsl, part); p; p = strstr(p + 1, part)) ++n;
    return n;
}

static void check(const char *label, int ok) {
    ++checks;
    failures += !ok;
    if (!ok) printf("FAIL %s\n", label);
}

/* The lines of one written half lane: the rounding (only with the switch on),
 * then the packed view with the bits of the rounded value, in both modes. */
static int half_lane(unsigned index, char lane) {
    const unsigned c = (unsigned)(strchr("xyzw", lane) - "xyzw"), ri = index / 2;
    const char rc = "xyzw"[(index & 1) * 2 + c / 2];
    char round[96], packed[256], both[360];
    snprintf(round, sizeof round, "      h[%u].%c = f16tof32(f32tof16(h[%u].%c));\n", index, lane, index, lane);
    snprintf(packed, sizeof packed,
             "      rb[%u].%c = (rb[%u].%c & 0x%08Xu) | ((f32tof16(h[%u].%c) & 65535u) << %u);\n"
             "      r[%u].%c = asfloat(rb[%u].%c);\n",
             ri, rc, ri, rc, c & 1 ? 0xffffu : 0xffff0000u, index, lane, (c & 1) * 16, ri, rc, ri, rc);
    snprintf(both, sizeof both, "%s%s", round, packed);
    return count(packed) == 1 && count(round) == (unsigned)rounds && count(both) == (unsigned)rounds;
}

static u32 program(unsigned n, u8 *code);

static void writes(void) {
    u8 code[64], *p = code;
    op(&p, MOV, HD(5) | XYZW | END, COL0, 0, 0, EXEC);
    decompile(code, p);
    check("a half register gets its four lanes", half_lane(5, 'x') && half_lane(5, 'y') && half_lane(5, 'z') && half_lane(5, 'w'));

    p = code;
    op(&p, MOV, HD(2) | X | CC, COL0, 0, 0, EXEC);
    op(&p, MOV, HD(7) | X | END, COL0, 0, 0, WHEN_GT);
    decompile(code, p);
    check("a lane that is written when a condition holds",
          count("      if (_p.x) { h[7].x = _v.x;\n") == 1 && half_lane(7, 'x'));
    check("the condition code of a half register rounds",
          count("cc0.x = h[2].x;") == (unsigned)rounds &&
          count("cc0.x = f16tof32(f32tof16(h[2].x));") == (unsigned)!rounds);

    p = code;
    op(&p, MOV, RD(2) | X | CC, COL0, 0, 0, EXEC);
    op(&p, MOV, X | CC | NO_DEST | END, COL0, 0, 0, EXEC);
    decompile(code, p);
    check("the condition code of a full register, and of no register, stay",
          count("cc0.x = r[2].x;") == 1 && count("cc0.x = _v.x;") == 1);
    check("a full register gives its two halves",
          count("h[4].x = f16tof32(rb[2].x & 65535u);") == 1 && count("h[4].y = f16tof32(rb[2].x >> 16);") == 1);
    check("no rounding without a half register", count("f32tof16(h[") == 0);
}

/* Each operation with half sources, with full sources, and with a sign. */
static void reads(void) {
    static const struct { u32 opcode; const char *name; unsigned sources; int exact; } ops[] = {
        {MOV, "MOV", 1, 0}, {MUL, "MUL", 2, 0}, {ADD, "ADD", 2, 0}, {MAD, "MAD", 3, 0}, {DP3, "DP3", 2, 0},
        {DP4, "DP4", 2, 0}, {MIN, "MIN", 2, 0}, {MAX, "MAX", 2, 0}, {TEX, "TEX", 1, 0}, {RCP, "RCP", 1, 0},
        {RSQ, "RSQ", 1, 0}, {EX2, "EX2", 1, 0}, {LG2, "LG2", 1, 0}, {LRP, "LRP", 3, 0}, {COS, "COS", 1, 0},
        {SIN, "SIN", 1, 0}, {POW, "POW", 2, 0}, {TXL, "TXL", 2, 0}, {TXB, "TXB", 2, 0}, {DP2, "DP2", 2, 0},
        {NRM, "NRM", 1, 0}, {DIV, "DIV", 2, 0},
        {SLT, "SLT", 2, 1}, {SGE, "SGE", 2, 1}, {SLE, "SLE", 2, 1}, {SGT, "SGT", 2, 1}, {SNE, "SNE", 2, 1},
        {SEQ, "SEQ", 2, 1}, {FRC, "FRC", 1, 1}, {FLR, "FLR", 1, 1}, {PK2H, "PK2H", 1, 1}, {UP4UB, "UP4UB", 1, 1},
        {DIVSQ, "DIVSQ", 2, 1}, {LIF, "LIF", 1, 1}};
    char label[96], plain[40], rounded[64];
    for (unsigned i = 0; i < sizeof ops / sizeof *ops; ++i) {
        u8 code[64], *p = code;
        op(&p, ops[i].opcode, RD(9) | XYZW | END, HS(11), HS(12), HS(13), EXEC);
        decompile(code, p);
        for (unsigned s = 0; s < ops[i].sources; ++s) {
            const int round_here = !rounds && ops[i].exact;
            snprintf(plain, sizeof plain, "(h[%u]).xyzw", 11 + s);
            snprintf(rounded, sizeof rounded, "(f16tof32(f32tof16(h[%u]))).xyzw", 11 + s);
            snprintf(label, sizeof label, "%s source %u: %s", ops[i].name, s, round_here ? "rounds" : "as it is");
            check(label, (count(plain) > 0) == !round_here && (count(rounded) > 0) == round_here);
        }
        p = code;
        op(&p, ops[i].opcode, RD(9) | XYZW | END, RS(3), RS(4), RS(5), EXEC);
        decompile(code, p);
        snprintf(label, sizeof label, "%s with full registers", ops[i].name);
        check(label, count("f32tof16") == 0 && count("(asfloat(rb[3])).xyzw") > 0);
    }
    u8 code[64], *p = code;
    op(&p, SGT, RD(9) | XYZW | END, HS(11) | NEGATE, HS(12) | ABS1, 0, EXEC);
    decompile(code, p);
    if (rounds)
        check("the signs of a comparison", count("asfloat(asuint((h[11]).xyzw) ^ 0x80000000u)") == 1 && count("abs((h[12]).xyzw)") == 1);
    else
        check("the signs of a comparison come after the rounding",
              count("asfloat(asuint((f16tof32(f32tof16(h[11]))).xyzw) ^ 0x80000000u)") == 1 &&
              count("abs((f16tof32(f32tof16(h[12]))).xyzw)") == 1);
}

/* Programs for the comparison of whole texts. */
static u32 program(unsigned n, u8 *code) {
    u8 *p = code;
    if (n < 0x40) {
        op(&p, MOV, HD(n & 7) | (n % 15 + 1) << 9 | (n & 8 ? CC : 0), COL0, 0, 0, EXEC);
        op(&p, n % 2 ? SGE : MUL, HD(3) | XYZW, HS(n & 7), HS(3), 0, n & 16 ? WHEN_GT : EXEC);
        op(&p, n % 3 ? FRC : ADD, (n & 32 ? RD(2) : HD(4)) | XYZW, HS(3), RS(1), 0, EXEC);
        op(&p, LRP, HD(0) | XYZW | END, HS(4), HS(3), RS(0), EXEC);
    }
    return (u32)(p - code);
}

int main(int argc, char **argv) {
    const char *value = getenv("RSX_FP_HALF_ROUND");
    rounds = !value || strcmp(value, "0") != 0;
    if (argc == 2 && !strcmp(argv[1], "--all")) {
        for (unsigned n = 0; n < 0x40; ++n) {
            u8 code[64];
            decompile(code, code + program(n, code));
            printf("--- %u\n%s", n, hlsl);
        }
        return 0;
    }
    writes();
    reads();
    printf("checks=%u failures=%u\n", checks, failures);
    return failures ? 1 : 0;
}

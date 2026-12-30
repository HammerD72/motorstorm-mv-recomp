/* The occluder stage of a visibility job (motorstorm_visibility_occluder_stage) against the same stage in plain
   steps, on authored bodies: the whole local store must be equal. Then the inputs that the stage refuses. */
#include "visibility_occluders.h"
#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_float_simd.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { LS_SIZE = 0x40000, MEMORY_SIZE = 0x200000, TABLE = 0x1bbe0, PLACE = 304, ARENA = 0x3f270, BASE = 0x27080 };
static uint8_t* memory;
static uint8_t start[LS_SIZE], plain[LS_SIZE], fast[LS_SIZE];
static unsigned reads, fail_at;
static MotorstormOccluderRefusal why;
int g_spu_ls_watch_n;

static void require(int condition, const char* what, int round) {
    if (condition) return;
    fprintf(stderr, "FAIL: %s (round %d)\n", what, round);
    exit(1);
}
static uint32_t word(const uint8_t* at) {
    return (uint32_t)at[0] << 24 | (uint32_t)at[1] << 16 | (uint32_t)at[2] << 8 | at[3];
}
static void put(uint8_t* at, uint32_t value) {
    for (int i = 0; i < 4; ++i) at[i] = (uint8_t)(value >> (24 - 8 * i));
}
static void put_float(uint8_t* at, float value) {
    uint32_t bits;
    memcpy(&bits, &value, 4);
    put(at, bits);
}
static u128 quad(const uint8_t* ls, uint32_t address) {
    u128 value;
    for (int i = 0; i < 4; ++i) value._u32[i] = word(ls + address + 4 * i);
    return value;
}
static void put_quad(uint8_t* ls, uint32_t address, u128 value) {
    for (int i = 0; i < 4; ++i) put(ls + address + 4 * i, value._u32[i]);
}
/* The word at the address, and behind it the rest of its quadword in a circle. */
static u128 from(const uint8_t* ls, uint32_t address) {
    const u128 all = quad(ls, address & ~15u);
    u128 value;
    for (int i = 0; i < 4; ++i) value._u32[i] = all._u32[(address / 4 + i) % 4];
    return value;
}

/* ---- the stage in plain steps ---- */
static u128 splat(u128 value) { return spu_splat_u32(value._u32[0]); }
static u128 turn(u128 value, int words) {
    u128 out;
    for (int i = 0; i < 4; ++i) out._u32[i] = value._u32[(i + words) % 4];
    return out;
}
static u128 dot(u128 a, u128 b) {
    const u128 x = spu_fm(a, b), xy = spu_fma(turn(a, 1), turn(b, 1), x);
    return splat(spu_fma(turn(a, 2), turn(b, 2), xy));
}
static int greater(u128 a, u128 b) { return spu_fcgt(a, b)._u32[0] != 0; }
static u128 unit(u128 normal) {
    const u128 square = dot(normal, normal), guess = spu_fi(square, spu_frsqest(square));
    const u128 rest = spu_fnms(guess, spu_fm(guess, square), spu_splat_u32(0x3f800001));
    u128 out = spu_fm(normal, spu_fma(rest, spu_fm(guess, spu_splat_u32(0x3f000000)), guess));
    out._u32[3] = normal._u32[3];
    return out;
}
static u128 plane(u128 normal, u128 point) {
    normal._u32[3] = dot(normal, point)._u32[0] ^ 0x80000000u;
    return normal;
}
static u128 cross(u128 a, u128 b) {
    u128 left, right, out;
    for (int i = 0; i < 3; ++i) {
        left._u32[i] = a._u32[(i + 1) % 3];
        right._u32[i] = b._u32[(i + 2) % 3];
    }
    left._u32[3] = right._u32[3] = 0;
    out = spu_fm(left, right);
    for (int i = 0; i < 3; ++i) {
        left._u32[i] = a._u32[(i + 2) % 3];
        right._u32[i] = b._u32[(i + 1) % 3];
    }
    out = spu_fnms(left, right, out);
    out._u32[3] = 0;
    return out;
}
static u128 behind(u128 used, uint32_t size, u128 mask) {
    for (int i = 0; i < 4; ++i) used._u32[i] = (used._u32[i] + size + mask._u32[i]) & ~mask._u32[i];
    return used;
}
static u128 plus(u128 a, u128 b) {
    for (int i = 0; i < 4; ++i) a._u32[i] += b._u32[i];
    return a;
}
static void fetch(uint8_t* ls, uint32_t to, uint32_t address, uint32_t size) { memcpy(ls + to, memory + address, (size + 15) & ~15u); }

static void plain_stage(uint8_t* ls) {
    const u128 count = quad(ls, 0x166b0);
    u128 size, mask = from(ls, ARENA + 16);
    for (int i = 0; i < 4; ++i) size._u32[i] = (28 * count._u32[i] + 15) & ~15u;
    u128 used = behind(plus(size, from(ls, ARENA + 4)), 0, mask);
    const u128 list = from(ls, ARENA + 12);
    put(ls + ARENA + 4, used._u32[0]);
    put(ls + ARENA + 12, word(ls + ARENA + 8) + used._u32[0]);
    put_quad(ls, 0x166a0, list);
    fetch(ls, list._u32[0], word(ls + 0x16690), 28 * count._u32[0]);
    const u128 base = from(ls, ARENA + 8), faces = from(ls, ARENA + 12);
    mask = from(ls, ARENA + 16);
    const u128 edges = behind(from(ls, ARENA + 4), 180, mask), normals = behind(edges, 248, mask);
    const u128 corners = behind(normals, 240, mask), end = behind(corners, 720, mask);
    put_quad(ls, 0x16710, faces);
    put_quad(ls, 0x16700, plus(base, edges));
    put_quad(ls, 0x166f0, plus(base, normals));
    put_quad(ls, 0x166e0, plus(base, corners));
    put(ls + ARENA + 4, end._u32[0]);
    put(ls + ARENA + 12, word(ls + ARENA + 8) + end._u32[0]);
    const uint32_t f = faces._u32[0], e = base._u32[0] + edges._u32[0], n = base._u32[0] + normals._u32[0], c = base._u32[0] + corners._u32[0];
    const u128 eye = quad(ls, 0x16680);
    for (uint32_t i = 0; i < count._u32[0]; ++i) {
        const uint8_t* record = ls + list._u32[0] + 28 * i;
        const uint32_t nf = word(record), ne = word(record + 4);
        if (nf > 15 || ne > 31) continue;
        fetch(ls, f, word(record + 12), 12 * nf);
        fetch(ls, e, word(record + 16), 8 * ne);
        fetch(ls, n, word(record + 24), 16 * nf);
        fetch(ls, c, word(record + 20), 16 * word(record + 8));
        for (int k = 0x16740; k < 0x1675f; ++k) ls[k] = 0;
        u128 side = spu_splat_u32(0x3f800000), sum = spu_splat_u32(0), best = spu_splat_u32(0);
        for (uint32_t k = 0; k < nf; ++k) {
            const u128 normal = quad(ls, n + 16 * k);
            const uint32_t first = word(ls + e + 8 * word(ls + f + 12 * k));
            if (greater(spu_splat_u32(0), dot(spu_fs(quad(ls, c + 16 * first), eye), normal))) side = spu_splat_u32(0xbf800000);
            sum = spu_fma(normal, side, sum);
            for (int m = 0; m < 3; ++m) ls[0x16740 + word(ls + f + 12 * k + 4 * m)] ^= 1;
            put(ls + 0x16780 + 4 * k, k);
        }
        put_quad(ls, 0x16580, side);
        const uint32_t place = TABLE + PLACE * i;
        uint32_t planes = 0;
        for (uint32_t k = 0; k < ne; ++k) {
            if (!ls[0x16740 + k]) continue;
            const u128 p = quad(ls, c + 16 * word(ls + e + 8 * k)), q = quad(ls, c + 16 * word(ls + e + 8 * k + 4));
            const u128 a = spu_fs(p, eye), b = spu_fs(q, eye);
            put_quad(ls, place + 16 * planes++, plane(unit(spu_fm(cross(a, b), side)), eye));
            const u128 to_p = dot(a, a), to_q = dot(b, b);
            if (greater(to_p, to_q)) {
                if (greater(to_p, best)) { best = to_p; put_quad(ls, 0x16730, p); }
            } else if (greater(to_q, best)) { best = to_q; put_quad(ls, 0x16730, q); }
        }
        put_quad(ls, 0x16720, unit(sum));
        put_quad(ls, place + 16 * planes++, plane(quad(ls, 0x16720), quad(ls, 0x16730)));
        put(ls + place + 0x120, planes);
        put_quad(ls, 0x16760, spu_splat_u32(planes));
        put_quad(ls, 0x16770, spu_splat_u32(nf));
    }
}

/* ---- authored bodies ---- */
static uint32_t seed = 1;
static uint32_t any(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static float between(float a, float b) { return a + (b - a) * (float)(any() & 0xffffff) / 16777216.f; }
typedef struct { int faces, edges, corners, face[16][3], edge[32][2]; float corner[8][4], normal[16][4]; } Body;
static void triangle(Body* b, int i, int j, int k) {
    const int v[3] = { i, j, k }, f = b->faces++;
    float u[3], w[3];
    for (int n = 0; n < 3; ++n) {
        const int p = v[n], q = v[(n + 1) % 3];
        int e = 0;
        while (e < b->edges && !((b->edge[e][0] == p && b->edge[e][1] == q) || (b->edge[e][0] == q && b->edge[e][1] == p))) ++e;
        if (e == b->edges) { b->edge[e][0] = p; b->edge[e][1] = q; ++b->edges; }
        b->face[f][n] = e;
        u[n] = b->corner[j][n] - b->corner[i][n];
        w[n] = b->corner[k][n] - b->corner[i][n];
    }
    const float c[3] = { u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0] };
    float length = sqrtf(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
    if (!(length > 0)) length = 1;
    for (int n = 0; n < 3; ++n) b->normal[f][n] = c[n] / length;
    b->normal[f][3] = between(-9, 9);
}
static void make_body(Body* b, float scale) {
    static const float box[8][3] = { { -1, -1, -1 }, { 1, -1, -1 }, { 1, 1, -1 }, { -1, 1, -1 }, { -1, -1, 1 }, { 1, -1, 1 }, { 1, 1, 1 }, { -1, 1, 1 } };
    static const int sides[6][4] = { { 0, 3, 2, 1 }, { 4, 5, 6, 7 }, { 0, 1, 5, 4 }, { 1, 2, 6, 5 }, { 2, 3, 7, 6 }, { 3, 0, 4, 7 } };
    const int kind = (int)(any() % 3);   /* a box, a pyramid of four corners, a sheet */
    float axes[3][3], at[3];
    memset(b, 0, sizeof *b);
    for (int i = 0; i < 9; ++i) axes[i / 3][i % 3] = between(-20, 20) * scale;
    for (int i = 0; i < 3; ++i) at[i] = between(-400, 400) * scale;
    b->corners = kind ? 4 : 8;
    for (int c = 0; c < b->corners; ++c) {
        const float* s = kind == 1 ? box[c == 0 ? 0 : c == 1 ? 2 : c == 2 ? 5 : 7] : box[c];
        for (int n = 0; n < 3; ++n) b->corner[c][n] = at[n] + axes[n][0] * s[0] + axes[n][1] * s[1] + axes[n][2] * s[2];
        b->corner[c][3] = between(-2, 2);
    }
    if (!kind) for (int q = 0; q < 6; ++q) { triangle(b, sides[q][0], sides[q][1], sides[q][2]); triangle(b, sides[q][0], sides[q][2], sides[q][3]); }
    else if (kind == 1) { triangle(b, 0, 1, 2); triangle(b, 0, 2, 3); triangle(b, 0, 3, 1); triangle(b, 1, 3, 2); }
    else { triangle(b, 0, 1, 2); triangle(b, 0, 2, 3); }
}
/* Main memory and the local store at the start of the stage. */
static uint32_t prepare(uint32_t bodies, float scale) {
    static Body b;
    uint32_t at = 0x10000;
    const uint32_t list = at;
    const float eye[4] = { between(-300, 300), between(-20, 60), between(-300, 300), between(-1, 1) };
    for (uint32_t i = 0; i < LS_SIZE; i += 4) put(start + i, any());
    at += (28 * bodies + 127) & ~127u;
    for (uint32_t i = 0; i < bodies; ++i) {
        make_body(&b, scale);
        if (any() % 20 == 0) memcpy(b.corner[any() % (unsigned)b.corners], eye, 12);
        if (any() % 20 == 0) memset(b.normal[any() % (unsigned)b.faces], 0, 16);
        uint8_t* record = memory + list + 28 * i;
        uint32_t nf = (uint32_t)b.faces, ne = (uint32_t)b.edges, address[4];
        address[0] = at;
        for (int k = 0; k < 3 * b.faces; ++k, at += 4) put(memory + at, (uint32_t)b.face[k / 3][k % 3]);
        address[1] = at = (at + 31) & ~15u;
        for (int k = 0; k < 2 * b.edges; ++k, at += 4) put(memory + at, (uint32_t)b.edge[k / 2][k % 2]);
        address[2] = at = (at + 31) & ~15u;
        for (int k = 0; k < 4 * b.corners; ++k, at += 4) put_float(memory + at, b.corner[k / 4][k % 4]);
        address[3] = at;
        for (int k = 0; k < 4 * b.faces; ++k, at += 4) put_float(memory + at, b.normal[k / 4][k % 4]);
        if (any() % 16 == 0) nf = 16 + any() % 4;         /* the stage passes over such a body */
        else if (any() % 16 == 0) ne = 32 + any() % 4;
        put(record, nf);
        put(record + 4, ne);
        put(record + 8, (uint32_t)b.corners);
        for (int k = 0; k < 4; ++k) put(record + 12 + 4 * k, address[k]);
    }
    const uint32_t used = any() % 0x200 & ~15u;
    put(start + 0x166b0, bodies);
    put(start + 0x16690, list);
    put(start + 0x166c0, TABLE);
    for (int i = 0; i < 4; ++i) put_float(start + 0x16680 + 4 * i, eye[i]);
    put(start + ARENA + 4, used);
    put(start + ARENA + 8, BASE);
    put(start + ARENA + 12, BASE + used);
    put(start + ARENA + 16, 15);
    return list;
}
static int read_memory(uint32_t local_address, uint32_t address, uint32_t size, void* owner) {
    require(owner == fast, "the owner comes back", 0);
    if (++reads == fail_at) return 0;
    require(size && !(size & 15) && !(local_address & 15) && address + size <= MEMORY_SIZE, "a read is one that an SPU can do", 0);
    memcpy(fast + local_address, memory + address, size);
    return 1;
}
static int run_fast(void) {
    memcpy(fast, start, LS_SIZE);
    reads = 0;
    return motorstorm_visibility_occluder_stage(fast, ARENA, read_memory, fast, &why);
}
/* After a refusal the original runs from its start: the state of the stage is as before. The cause is the one named. */
static void refused(const char* what, MotorstormOccluderRefusal cause) {
    require(!run_fast() && why == cause, what, 0);
    require(!memcmp(fast + 0x16580, start + 0x16580, 16) && !memcmp(fast + 0x16680, start + 0x16680, 0x167c0 - 0x16680) &&
            !memcmp(fast + ARENA, start + ARENA, 20), "a refusal leaves the state as it was", 0);
}

int main(void) {
    memory = calloc(MEMORY_SIZE, 1);
    if (!memory) return 2;
    prepare(3, 1);
    require(!run_fast() && why == OCCLUDER_NO_FLOAT_MODE, "without the mode of the SPU the stage does not run", 0);
    const uint64_t scope = spu_sf_simd_enter();
    if (g_spu_sf_simd_scope != 2) { puts("SKIP: this host has no fused operations"); return 0; }
    unsigned bodies = 0;
    for (int round = 0; round < 3000; ++round) {
        /* some rounds with numbers near both ends of the range */
        const float scale = round % 11 == 3 ? 1e19f : round % 11 == 7 ? 1e-19f : 1.f;
        const uint32_t count = 1 + any() % (round % 9 ? 24 : 144);
        prepare(count, scale);
        bodies += count;
        memcpy(plain, start, LS_SIZE);
        plain_stage(plain);
        require(run_fast(), "the stage runs", round);
        for (uint32_t i = 0; i < LS_SIZE; ++i)
            if (plain[i] != fast[i]) {
                fprintf(stderr, "FAIL: local store 0x%05X is %02X, in plain steps %02X (round %d, %u bodies)\n", i, fast[i], plain[i], round, count);
                return 1;
            }
    }
    /* what it refuses */
    uint32_t list = prepare(4, 1);
    const uint32_t record = list + 28 * 2;
    put(memory + record, 2);
    put(memory + record + 4, 5);
    const uint32_t faces = word(memory + record + 12), edges = word(memory + record + 16);
    const uint32_t old_face = word(memory + faces + 4), old_corner = word(memory + edges + 12), corners = word(memory + record + 8);
    put(memory + faces + 4, 5); refused("a face with an edge that is not there", OCCLUDER_NO_INDEX); put(memory + faces + 4, old_face);
    put(memory + edges + 12, corners); refused("an edge with a corner that is not there", OCCLUDER_NO_INDEX); put(memory + edges + 12, old_corner);
    put(memory + record, 0); refused("a body without a face", OCCLUDER_NO_BODY); put(memory + record, 2);
    put(memory + record + 4, 0); refused("a body without an edge", OCCLUDER_NO_BODY); put(memory + record + 4, 5);
    put(memory + record + 8, 46); refused("more corners than the buffer holds", OCCLUDER_NO_BODY); put(memory + record + 8, corners);
    require(run_fast() && reads > 9, "the same bodies without a fault run", 0);
    const unsigned all = reads;
    for (fail_at = 1; fail_at <= all; ++fail_at) refused("a read that fails", OCCLUDER_NO_MEMORY);
    fail_at = 0;
    put(start + 0x166b0, 0); refused("no body", OCCLUDER_NO_LIST); put(start + 0x166b0, 4);
    put(start + 0x166c0, TABLE + 16); refused("another table", OCCLUDER_NO_LIST); put(start + 0x166c0, TABLE);
    put(start + ARENA + 12, 0x26000); refused("buffers in the fixed data", OCCLUDER_NO_BUFFERS);
    put(start + ARENA + 12, 0x3ffb0); refused("buffers behind the end", OCCLUDER_NO_BUFFERS);
    prepare(145, 1); refused("more bodies than the table holds", OCCLUDER_NO_LIST);
    spu_sf_simd_leave(scope);
    printf("PASS occluder stage: 3000 rounds, %u bodies, every byte of the local store equal\n", bodies);
    free(memory);
    return 0;
}

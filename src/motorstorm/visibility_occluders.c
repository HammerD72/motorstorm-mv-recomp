/* The occluder stage of a visibility job (MS_NATIVE_OCCLUDERS).
 *
 * Main memory holds the occluders of a world: convex bodies with triangles as faces. A record has seven
 * words: the number of faces, of edges and of corners, and the addresses of the three edges of each face,
 * of the two corners of each edge, of the corners and of the normals of the faces. Every job of a view
 * reads all records and then body after body. The edges between a face that looks at the eye and one that
 * does not are the outline of a body: each gives a plane through the eye. One more plane closes the body
 * in front.
 *
 * The lifted stage does this with four DMA commands for each body, of six channel writes each, and one
 * operation at a time. This file does the same operations in the same order, with the bits of the SPU:
 * each result that the host cannot give goes to the exact helpers of the runtime (spu_helpers.h). */
#include "visibility_occluders.h"
#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_float_simd.h"
#include <string.h>

#if SPU_SF_FAST
#if defined(_MSC_VER) && !defined(__clang__)
#define STAGE_SWAP _byteswap_ulong
#else
#define STAGE_SWAP __builtin_bswap32
#endif
#define STAGE_INLINE static __attribute__((always_inline)) inline

/* The local store of the job (debug US). */
enum {
    stage_side = 0x16580, stage_eye = 0x16680, stage_list = 0x16690, stage_records = 0x166a0,
    stage_count = 0x166b0, stage_table = 0x166c0, stage_corners = 0x166e0, stage_normals = 0x166f0,
    stage_edges = 0x16700, stage_faces = 0x16710, stage_front = 0x16720, stage_farthest = 0x16730,
    stage_flags = 0x16740, stage_planes_done = 0x16760, stage_faces_done = 0x16770, stage_order = 0x16780,
    stage_state_end = 0x167c0,
    plane_table = 0x1bbe0, plane_places = 144, place_size = 304, place_count = 0x120, record_size = 28,
    data_end = 0x27010, store_end = 0x40000
};

STAGE_INLINE uint32_t word_at(const uint8_t* ls, unsigned address) {
    uint32_t value;
    memcpy(&value, ls + address, sizeof(value));
    return STAGE_SWAP(value);
}
STAGE_INLINE void put_word(uint8_t* ls, unsigned address, uint32_t value) {
    value = STAGE_SWAP(value);
    memcpy(ls + address, &value, sizeof(value));
}
STAGE_INLINE __m128i swap_words(__m128i value) {
    value = _mm_or_si128(_mm_slli_epi16(value, 8), _mm_srli_epi16(value, 8));
    return _mm_shufflehi_epi16(_mm_shufflelo_epi16(value, 0xb1), 0xb1);
}
STAGE_INLINE __m128i quad_at(const uint8_t* ls, unsigned address) {
    return swap_words(_mm_loadu_si128((const __m128i*)(ls + address)));
}
STAGE_INLINE void put_quad(uint8_t* ls, unsigned address, __m128i value) {
    _mm_storeu_si128((__m128i*)(ls + address), swap_words(value));
}
STAGE_INLINE __m128i splat(__m128i value) { return _mm_shuffle_epi32(value, 0); }
STAGE_INLINE uint32_t first(__m128i value) { return (uint32_t)_mm_cvtsi128_si32(value); }

/* The float operations of the SPU. A result of 2^127 and above is not one of the host. */
#define STAGE_CHECKED(result, exact) \
    (__builtin_expect(_mm_movemask_epi8(spu_sf_fast_bad(result)) == 0, 1) ? (result) : spu__sf_ld(exact))
STAGE_INLINE __m128i subtract(__m128i a, __m128i b) {
    const __m128i result = spu_sf_fast_sub(a, b);
    return STAGE_CHECKED(result, spu_fs(spu__sf_st(a), spu__sf_st(b)));
}
STAGE_INLINE __m128i multiply(__m128i a, __m128i b) {
    const __m128i result = spu_sf_fast_mul(a, b);
    return STAGE_CHECKED(result, spu_fm(spu__sf_st(a), spu__sf_st(b)));
}
/* a * b + c */
STAGE_INLINE __m128i multiply_add(__m128i a, __m128i b, __m128i c) {
    const __m128i result = spu_sf_fast_fma(a, b, c);
    return STAGE_CHECKED(result, spu_fma(spu__sf_st(a), spu__sf_st(b), spu__sf_st(c)));
}
/* c - a * b */
STAGE_INLINE __m128i subtract_product(__m128i a, __m128i b, __m128i c) {
    const __m128i result = spu_sf_fast_fma(_mm_xor_si128(a, _mm_set1_epi32((int)0x80000000u)), b, c);
    return STAGE_CHECKED(result, spu_fnms(spu__sf_st(a), spu__sf_st(b), spu__sf_st(c)));
}
STAGE_INLINE int greater(__m128i a, __m128i b) { return spu_fcgt(spu__sf_st(a), spu__sf_st(b))._u32[0] != 0; }

/* x * x + y * y + z * z of two vectors, in each lane. */
STAGE_INLINE __m128i dot(__m128i a, __m128i b) {
    const __m128i x = multiply(a, b);
    const __m128i xy = multiply_add(_mm_shuffle_epi32(a, 0x39), _mm_shuffle_epi32(b, 0x39), x);
    return splat(multiply_add(_mm_shuffle_epi32(a, 0x4e), _mm_shuffle_epi32(b, 0x4e), xy));
}
STAGE_INLINE __m128i with_fourth(__m128i three, __m128i fourth) {
    const __m128i mask = _mm_set_epi32(-1, 0, 0, 0);
    return _mm_or_si128(_mm_andnot_si128(mask, three), _mm_and_si128(mask, fourth));
}
/* The first three words get the length 1, the fourth stays. */
STAGE_INLINE __m128i unit(__m128i normal) {
    const __m128i square = dot(normal, normal);
    const __m128i guess = spu__sf_ld(spu_fi(spu__sf_st(square), spu_frsqest(spu__sf_st(square))));
    const __m128i rest = subtract_product(guess, multiply(guess, square), _mm_set1_epi32(0x3f800001));
    const __m128i scale = multiply_add(rest, multiply(guess, _mm_set1_epi32(0x3f000000)), guess);
    return with_fourth(multiply(normal, scale), normal);
}
/* The plane with this normal through the point. */
STAGE_INLINE __m128i plane_through(__m128i normal, __m128i point) {
    return with_fourth(normal, _mm_xor_si128(dot(normal, point), _mm_set1_epi32((int)0x80000000u)));
}

typedef struct { unsigned faces, edges, normals, corners; } Buffers;

/* One body, from its buffers to its planes. The planes go out in the order of the original: a body with more
 * of them than its place in the table holds runs into the next place there too. */
static void make_planes(uint8_t* ls, unsigned face_count, unsigned edge_count, unsigned place, const Buffers* at,
                        __m128i eye) {
    uint8_t* const flags = ls + stage_flags;
    memset(flags, 0, 31);   /* one for each edge; the last byte of the two quadwords stays */
    __m128i front = _mm_setzero_si128(), side = _mm_set1_epi32(0x3f800000);
    for (unsigned face = 0; face < face_count; ++face) {
        const unsigned edges = at->faces + 12 * face, edge = word_at(ls, edges);
        const __m128i normal = quad_at(ls, at->normals + 16 * face);
        const __m128i corner = quad_at(ls, at->corners + 16 * word_at(ls, at->edges + 8 * edge));
        /* Once a face looks away, all later ones count with this sign. */
        if (greater(_mm_setzero_si128(), dot(subtract(corner, eye), normal))) side = _mm_set1_epi32((int)0xbf800000u);
        front = multiply_add(normal, side, front);
        flags[edge] ^= 1;   /* an edge between two faces of one kind ends with 0 */
        flags[word_at(ls, edges + 4)] ^= 1;
        flags[word_at(ls, edges + 8)] ^= 1;
        put_word(ls, stage_order + 4 * face, face);
    }
    __m128i farthest = quad_at(ls, stage_farthest), distance = _mm_setzero_si128();
    unsigned planes = 0;
    for (unsigned edge = 0; edge < edge_count; ++edge) {
        if (!flags[edge]) continue;
        const __m128i p = quad_at(ls, at->corners + 16 * word_at(ls, at->edges + 8 * edge));
        const __m128i q = quad_at(ls, at->corners + 16 * word_at(ls, at->edges + 8 * edge + 4));
        const __m128i a = subtract(p, eye), b = subtract(q, eye);
        const __m128i a_yzx = _mm_shuffle_epi32(a, 0xc9), a_zxy = _mm_shuffle_epi32(a, 0xd2);
        const __m128i b_yzx = _mm_shuffle_epi32(b, 0xc9), b_zxy = _mm_shuffle_epi32(b, 0xd2);
        const __m128i cross = subtract_product(a_zxy, b_yzx, multiply(a_yzx, b_zxy));
        const __m128i normal = unit(multiply(cross, side));
        put_quad(ls, place + 16 * planes++, plane_through(normal, eye));
        const __m128i to_p = dot(a, a), to_q = dot(b, b);
        const int p_is_further = greater(to_p, to_q);
        const __m128i further = p_is_further ? to_p : to_q;
        if (greater(further, distance)) {
            distance = further;
            farthest = p_is_further ? p : q;
        }
    }
    front = unit(front);
    put_quad(ls, place + 16 * planes++, plane_through(front, farthest));
    put_word(ls, place + place_count, planes);
    put_quad(ls, stage_side, side);
    put_quad(ls, stage_front, front);
    put_quad(ls, stage_farthest, farthest);
    put_quad(ls, stage_planes_done, _mm_set1_epi32((int)planes));
    put_quad(ls, stage_faces_done, _mm_set1_epi32((int)face_count));
}

/* lqx and rotqby: the word at the address comes first, and the rest of its quadword follows in a circle. The
 * original stores such registers whole. */
static __m128i words_from(const uint8_t* ls, unsigned address) {
    const unsigned quad = address & ~15u;
    return _mm_set_epi32((int)word_at(ls, quad + ((address + 12) & 15)), (int)word_at(ls, quad + ((address + 8) & 15)),
                         (int)word_at(ls, quad + ((address + 4) & 15)), (int)word_at(ls, address));
}
/* The next free offset behind `size` more bytes. */
static __m128i next_offset(__m128i used, __m128i size, __m128i mask) {
    return _mm_andnot_si128(mask, _mm_add_epi32(_mm_add_epi32(used, size), mask));
}
static int is_buffer(unsigned address, unsigned size) {
    return !(address & 15) && address >= data_end && address <= store_end && size <= store_end - address;
}
/* The stage did not run: say why. */
static int refused(MotorstormOccluderRefusal* refusal, MotorstormOccluderRefusal why) { *refusal = why; return 0; }

/* The allocator has the bytes in use at +4, its base at +8, the next address at +12 and the alignment mask at +16. */
static int run_stage(uint8_t* ls, unsigned arena, MotorstormOccluderRead read, void* owner, MotorstormOccluderRefusal* refusal) {
    const __m128i count = quad_at(ls, stage_count);
    const unsigned records = first(count);
    if (!records || records > plane_places || word_at(ls, stage_table) != plane_table) return refused(refusal, OCCLUDER_NO_LIST);

    /* 28 bytes for each record, in whole quadwords */
    const __m128i bytes = _mm_slli_epi32(_mm_sub_epi32(_mm_slli_epi32(count, 3), count), 2);
    const __m128i size = _mm_and_si128(_mm_add_epi32(bytes, _mm_set1_epi32(15)), _mm_set1_epi32(-16));
    const __m128i list = words_from(ls, arena + 12);
    __m128i mask = words_from(ls, arena + 16);
    const unsigned used = first(next_offset(words_from(ls, arena + 4), size, mask));
    put_word(ls, arena + 4, used);
    put_word(ls, arena + 12, word_at(ls, arena + 8) + used);
    put_quad(ls, stage_records, list);
    if (!is_buffer(first(list), first(size))) return refused(refusal, OCCLUDER_NO_BUFFERS);
    if (!read(first(list), word_at(ls, stage_list), first(size), owner)) return refused(refusal, OCCLUDER_NO_MEMORY);

    /* room for 15 faces, 31 edges, 15 normals and 45 corners */
    const __m128i base = words_from(ls, arena + 8), faces = words_from(ls, arena + 12);
    mask = words_from(ls, arena + 16);
    const __m128i edges = next_offset(words_from(ls, arena + 4), _mm_set1_epi32(180), mask);
    const __m128i normals = next_offset(edges, _mm_set1_epi32(248), mask);
    const __m128i corners = next_offset(normals, _mm_set1_epi32(240), mask);
    const unsigned end = first(next_offset(corners, _mm_set1_epi32(720), mask));
    put_quad(ls, stage_faces, faces);
    put_quad(ls, stage_edges, _mm_add_epi32(base, edges));
    put_quad(ls, stage_normals, _mm_add_epi32(base, normals));
    put_quad(ls, stage_corners, _mm_add_epi32(base, corners));
    put_word(ls, arena + 4, end);
    put_word(ls, arena + 12, first(base) + end);
    const Buffers at = { first(faces), first(base) + first(edges), first(base) + first(normals), first(base) + first(corners) };
    if (!is_buffer(at.faces, 192) || !is_buffer(at.edges, 256) || !is_buffer(at.normals, 240) ||
        !is_buffer(at.corners, 720)) return refused(refusal, OCCLUDER_NO_BUFFERS);

    const __m128i eye = quad_at(ls, stage_eye);
    for (unsigned index = 0; index < records; ++index) {
        const unsigned record = first(list) + record_size * index;
        const unsigned face_count = word_at(ls, record), edge_count = word_at(ls, record + 4);
        const unsigned corner_count = word_at(ls, record + 8);
        if (face_count > 15 || edge_count > 31) continue;   /* the original passes over it too */
        if (!face_count || !edge_count || !corner_count || corner_count > 45) return refused(refusal, OCCLUDER_NO_BODY);
        if (!read(at.faces, word_at(ls, record + 12), (12 * face_count + 15) & ~15u, owner) ||
            !read(at.edges, word_at(ls, record + 16), (8 * edge_count + 15) & ~15u, owner) ||
            !read(at.normals, word_at(ls, record + 24), 16 * face_count, owner) ||
            !read(at.corners, word_at(ls, record + 20), 16 * corner_count, owner)) return refused(refusal, OCCLUDER_NO_MEMORY);
        for (unsigned i = 0; i < 3 * face_count; ++i)
            if (word_at(ls, at.faces + 4 * i) >= edge_count) return refused(refusal, OCCLUDER_NO_INDEX);
        for (unsigned i = 0; i < 2 * edge_count; ++i)
            if (word_at(ls, at.edges + 4 * i) >= corner_count) return refused(refusal, OCCLUDER_NO_INDEX);
        make_planes(ls, face_count, edge_count, plane_table + place_size * index, &at, eye);
    }
    return 1;
}
#endif

int motorstorm_visibility_occluder_stage(uint8_t* ls, unsigned arena, MotorstormOccluderRead read, void* owner,
                                         MotorstormOccluderRefusal* refusal) {
#if SPU_SF_FAST
    if ((arena & 3) || arena < data_end || arena > store_end - 20) return refused(refusal, OCCLUDER_NO_BUFFERS);
    if (g_spu_sf_simd_scope != 2 || !spu_sf_in_held_spu_mode()) return refused(refusal, OCCLUDER_NO_FLOAT_MODE);
    uint8_t side[16], state[stage_state_end - stage_records], words[20];
    memcpy(side, ls + stage_side, sizeof(side));
    memcpy(state, ls + stage_records, sizeof(state));
    memcpy(words, ls + arena, sizeof(words));
    if (run_stage(ls, arena, read, owner, refusal)) return 1;
    memcpy(ls + stage_side, side, sizeof(side));
    memcpy(ls + stage_records, state, sizeof(state));
    memcpy(ls + arena, words, sizeof(words));
#else
    (void)ls; (void)arena; (void)read; (void)owner;
    *refusal = OCCLUDER_NO_FLOAT_MODE;
#endif
    return 0;
}

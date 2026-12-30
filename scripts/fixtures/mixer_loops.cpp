// Authored test of the native mixer loops: src/motorstorm/mixer_loops.cpp and
// mixer_loops_adapter.cpp. No game data and no code of the game.
//
// The reference does the arithmetic of the SPU with whole numbers (spu_float.h), one sample after
// the other. The loops behind the binding are authored stand-ins with the registers of the lifted
// loops. They count their stores, so the test sees which passes the lifted code did.
//
// argv[1]: core  the functions of mixer_loops.cpp against the reference
//          bound the loops behind the binding: the whole context after both forms
//          log   calls with known numbers for the line of the log
#include "mixer_loops.h"
#include "native_cpu.h"
#include "spu_context.h"
#include "spu_float.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <immintrin.h>
#include <memory>
#include <vector>

using namespace motorstorm::game;
using std::uint32_t;
using std::uint8_t;

[[noreturn]] static void fail(const char* name, const char* what, unsigned round) {
    std::printf("FAILED %s, round %u: %s\n", name, round, what);
    std::fflush(stdout);
    std::_Exit(1);
}

// ---- Numbers ------------------------------------------------------------------------------------

static uint32_t seed = 1;
static uint32_t next() {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}
static uint32_t below(uint32_t limit) { return next() % limit; }
static uint32_t bits_of(float value) {
    uint32_t bits;
    std::memcpy(&bits, &value, 4);
    return bits;
}
static float float_of(uint32_t bits) {
    float value;
    std::memcpy(&value, &bits, 4);
    return value;
}
static uint32_t ordinary(float size) {
    return bits_of(size * (float(int(next() & 0xffffff)) / 8388608.0f - 1.0f));
}
// Where the arithmetic changes: both zeros, numbers that count as zero, the smallest numbers, the
// limits of the native code (2^31, 2^63, 2^127) and the numbers that only the SPU has.
static uint32_t special() {
    static const uint32_t numbers[] = {
        0x00000000, 0x80000000, 0x00000001, 0x80000001, 0x007fffff, 0x807fffff, 0x00800000, 0x80800000,
        0x00800001, 0x3f800000, 0xbf800000, 0x3f800001, 0x33800000, 0x4effffff, 0x4f000000, 0x5effffff,
        0x5f000000, 0xdf000000, 0x7effffff, 0xfeffffff, 0x7f000000, 0xff000000, 0x7f7fffff, 0x7f800000,
        0xff800000, 0x7f800001, 0x7fc00000, 0x7fffffff, 0xffffffff};
    return numbers[below(sizeof numbers / sizeof *numbers)];
}
enum { shapes = 8 };
static uint32_t sample(unsigned shape) {
    switch (shape) {
    case 0: return ordinary(300);
    case 1: return next() & 0x80000000;                          // silence, both zeros
    case 2: return below(40) ? ordinary(300) : special();
    case 3: return next();                                       // any bits
    case 4: return ordinary(below(2) ? 1e-37f : 1e-20f);         // products and sums vanish
    case 5: return below(1500) ? ordinary(20000) : ordinary(3e38f);
    case 6: return below(900) ? ordinary(1) : 0x7f000000 - below(2); // just below 2^127 and at it
    default: return ordinary(1) & 0xffff0000;                    // few digits: sums cancel exactly
    }
}
static uint32_t factor(unsigned round) {
    switch (round % 6) {
    case 0: return special();
    case 1: return next();
    case 2: return 0x3f800000;
    default: return ordinary(2);
    }
}
static uint32_t get(const uint8_t* at) {
    return uint32_t(at[0]) << 24 | uint32_t(at[1]) << 16 | uint32_t(at[2]) << 8 | at[3];
}
static void put(uint8_t* at, uint32_t bits) {
    at[0] = uint8_t(bits >> 24);
    at[1] = uint8_t(bits >> 16);
    at[2] = uint8_t(bits >> 8);
    at[3] = uint8_t(bits);
}
static uint32_t size_of(uint32_t bits) { return bits & 0x7fffffff; }
static bool only_spu(uint32_t bits) { return (bits & 0x7f800000) == 0x7f800000; }

// ---- The reference --------------------------------------------------------------------------------

// One pass of a mixer loop. '+' gain and add, '*' gain, '=' copy, '0' fill with the four words of
// `value`. False: a number of the pass has the largest exponent, or a result is 2^127 or more.
// Then the pass writes nothing.
static bool reference_pass(char kind, uint8_t* target, const uint8_t* source, const uint32_t* value) {
    uint32_t result[32];
    bool fits = true;
    for (unsigned i = 0; i < 32; ++i) {
        const uint32_t v = value ? value[i & 3] : 0;
        const uint32_t x = kind == '0' ? 0 : get(source + 4 * i), y = get(target + 4 * i);
        switch (kind) {
        case '+':
            result[i] = spu_sf_madd(v, x, y, 0);
            fits = fits && !only_spu(v) && !only_spu(x) && !only_spu(y) && size_of(result[i]) < 0x7f000000;
            break;
        case '*':
            result[i] = spu_sf_mul(v, x);
            fits = fits && !only_spu(v) && !only_spu(x) && size_of(result[i]) < 0x7f000000;
            break;
        case '=': result[i] = x; break;
        default: result[i] = v;
        }
    }
    for (unsigned i = 0; fits && i < 32; ++i) put(target + 4 * i, result[i]);
    return fits;
}

// The filter. state: b0 b1 b2 a1 a2 x1 x2 y1 y2
static uint32_t reference_filter(uint8_t* target, const uint8_t* source, uint32_t* state, uint32_t passes) {
    for (unsigned i = 0; i < 9; ++i)
        if (size_of(state[i]) >= (i < 5 ? 0x4f000000u : 0x5f000000u)) return 0;
    for (uint32_t pass = 0; pass < passes; ++pass, target += 32, source += 32) {
        uint32_t now[9], out[8];
        std::memcpy(now, state, sizeof now);
        bool fits = true;
        for (unsigned i = 0; i < 8; ++i) {
            const uint32_t x = get(source + 4 * i);
            uint32_t sum = spu_sf_mul(now[0], x);
            sum = spu_sf_madd(now[5], now[1], sum, 0);
            sum = spu_sf_madd(now[6], now[2], sum, 0);
            sum = spu_sf_madd(now[7], now[3], sum, 0);
            sum = spu_sf_madd(now[8], now[4], sum, 0);
            fits = fits && size_of(x) < 0x5f000000 && size_of(sum) < 0x5f000000;
            now[6] = now[5];
            now[5] = x;
            now[8] = now[7];
            now[7] = out[i] = sum;
        }
        if (!fits) return pass;
        for (unsigned i = 0; i < 8; ++i) put(target + 4 * i, out[i]);
        std::memcpy(state, now, sizeof now);
    }
    return passes;
}

// ---- The functions of mixer_loops.cpp ---------------------------------------------------------------

// The caller's floating-point mode: the usual one, others with old flags, and the mode of the mixer.
struct CallerMode {
    unsigned before, usual;
    CallerMode() : usual(_mm_getcsr()) {
        static const unsigned modes[] = {0x1f80, 0x1fbf, 0x3f80, 0x5fa0, 0x7f80, 0x9f80, 0x1fc0, 0xffc0, 0xfff5};
        before = modes[below(sizeof modes / sizeof *modes)];
        _mm_setcsr(before);
    }
    bool kept() {
        const unsigned after = _mm_getcsr();
        _mm_setcsr(usual);
        // In the mode of the mixer the function leaves its flags. Nothing reads them there.
        return (before & 0xffc0) == 0xffc0 ? (after & 0xffc0) == 0xffc0 : after == before;
    }
};

static void check_core() {
    enum { size = 0xa000 };
    std::vector<uint8_t> memory(size), expected;
    for (unsigned round = 0; round < 9000; ++round) {
        static const char kinds[] = "+*=0";
        const char kind = kinds[round & 3];
        const unsigned shape = (round >> 2) % shapes;
        const uint32_t passes = below(8) ? below(33) : below(120), bytes = passes * 128;
        uint32_t source = 4 * below((size - bytes) / 4 + 1), target = 4 * below((size - bytes) / 4 + 1);
        if (round % 5 == 1) target = source;
        if (round % 5 == 2) { // the output a few words before or after the input
            target = source + 4 * below(80);
            if (below(2)) std::swap(source, target);
            if (target > size - bytes || source > size - bytes) target = source = 0;
        }
        for (uint32_t i = 0; i < size; i += 4)
            if (round < 32 || (i >= target && i < target + bytes) || (i >= source && i < source + bytes))
                put(&memory[i], sample(shape));
        uint32_t value[4];
        const uint32_t same = factor(round >> 4);
        for (auto& word : value) word = below(3) ? same : factor(next());
        expected = memory;
        uint32_t wanted = 0;
        while (wanted < passes && reference_pass(kind, expected.data() + target + wanted * 128,
                                                 expected.data() + source + wanted * 128, value)) ++wanted;
        float gain[4];
        uint8_t fill[16];
        for (unsigned i = 0; i < 4; ++i) {
            gain[i] = float_of(value[i]);
            put(fill + 4 * i, value[i]);
        }
        uint8_t* const to = memory.data() + target;
        const uint8_t* const from = memory.data() + source;
        uint32_t done = passes;
        CallerMode mode;
        if (kind == '+') done = mix_gain_add(to, from, gain, passes);
        else if (kind == '*') done = mix_gain(to, from, gain, passes);
        else if (kind == '=') mix_copy(to, from, passes);
        else mix_fill(to, fill, passes);
        const bool kept = mode.kept();
        const char name[] = {kind, 0};
        if (done != wanted) fail(name, "wrong number of passes", round);
        if (memory != expected) fail(name, "memory differs", round);
        if (!kept) fail(name, "the caller's floating-point mode changed", round);
    }
    for (unsigned round = 0; round < 1200; ++round) {
        const uint32_t passes = below(257), at = 4 * below((0x9000 - passes * 128) / 4 + 1);
        uint8_t* const gains = memory.data() + 0x9000 + 4 * below(100);
        for (uint32_t i = 0; i < 0x9000; i += 4) put(&memory[i], sample(round % shapes));
        for (unsigned i = 0; i < 8; ++i) put(gains + 4 * i, round % 3 ? ordinary(2) : factor(next()));
        expected = memory;
        uint32_t wanted = 0;
        for (; wanted < passes; ++wanted) {
            const uint32_t gain = get(gains + 4 * (wanted / 4 % 8)), value[4] = {gain, gain, gain, gain};
            uint8_t* const samples = expected.data() + at + wanted * 128;
            if (!reference_pass('*', samples, samples, value)) break;
        }
        CallerMode mode;
        const uint32_t done = mix_envelope(memory.data() + at, gains, passes);
        const bool kept = mode.kept();
        if (done != wanted) fail("envelope", "wrong number of passes", round);
        if (memory != expected) fail("envelope", "memory differs", round);
        if (!kept) fail("envelope", "the caller's floating-point mode changed", round);
    }
    for (unsigned round = 0; round < 6000; ++round) {
        const uint32_t passes = below(70);
        const uint32_t source = 4 * below(900), target = 0x4000 + 4 * below(900);
        for (uint32_t i = 0; i < 0x1000; i += 4) put(&memory[source + i], sample(round % shapes));
        uint32_t state[9];
        for (unsigned i = 0; i < 9; ++i) {
            // Factors of a filter that rings, one that grows, and any numbers.
            state[i] = i < 5 ? ordinary(round % 4 ? 0.9f : 2.5f) : sample(round % shapes);
            if (round % 9 == 8 && !below(4)) state[i] = special();
        }
        FilterState native = {float_of(state[0]), float_of(state[1]), float_of(state[2]), float_of(state[3]), float_of(state[4]),
                              float_of(state[5]), float_of(state[6]), float_of(state[7]), float_of(state[8])};
        expected = memory;
        const uint32_t wanted = reference_filter(expected.data() + target, expected.data() + source, state, passes < 64 ? passes : 64);
        CallerMode mode;
        const uint32_t done = mix_filter(memory.data() + target, memory.data() + source, native, passes);
        const bool kept = mode.kept();
        if (done != wanted) fail("filter", "wrong number of passes", round);
        if (memory != expected) fail("filter", "memory differs", round);
        if (std::memcmp(&native, state, sizeof state)) fail("filter", "the state differs", round);
        if (!kept) fail("filter", "the caller's floating-point mode changed", round);
    }
}

// ---- The program behind the binding -----------------------------------------------------------------

extern "C" {
SPU_THREAD_LOCAL void (*g_spu_trampoline_fn)(spu_context*) = nullptr;
void spu_indirect_branch(spu_context*) { fail("program", "a return without a caller", 0); }
}
static int lockstep = 0;
extern "C" int yz_lockstep_enabled(void) { return lockstep; }

static unsigned lifted_stores = 0, transfers = 0;
static bool other_effect = false;

static uint32_t word(const spu_context* c, int reg) { return c->gpr[reg]._u32[0]; }
static void add_to(spu_context* c, int reg, uint32_t amount) { for (auto& lane : c->gpr[reg]._u32) lane += amount; }
static void set_all(spu_context* c, int reg, uint32_t value) { for (auto& lane : c->gpr[reg]._u32) lane = value; }
static u128 load16(const spu_context* c, uint32_t address) {
    u128 value;
    for (unsigned i = 0; i < 4; ++i) value._u32[i] = get(c->ls + (address & 0x3fff0) + 4 * i);
    return value;
}
static void store16(spu_context* c, uint32_t address, const u128& value) {
    address &= 0x3fff0;
    for (unsigned i = 0; i < 4; ++i) put(c->ls + address + 4 * i, value._u32[i]);
    ++lifted_stores;
    if (address == 0x12f0 && c->policy_mode && c->image_id == 200) add_to(c, 121, 1); // the store with a side effect
}

struct Shape {
    const char* name;
    void (*lifted)(spu_context*);
    void (*bound)(spu_context*);
    char kind;
    int input, output, base, value, counter, end;
};
static void after_loop(spu_context*) {}
static void lifted_loop(spu_context* c, const Shape& s) {
    const bool address_counts = s.counter == s.input || s.counter == s.output;
    unsigned passes = 0;
    do {
        if (++passes > 6000) fail(s.name, "the loop does not end", passes);
        const uint32_t from = word(c, s.input), to = word(c, s.output) + (s.base ? word(c, s.base) : 0);
        u128 in[8], out[8];
        for (unsigned q = 0; q < 8; ++q) {
            if (s.input) in[q] = load16(c, from + 16 * q);
            out[q] = s.kind == '=' ? in[q] : c->gpr[s.value];
            const u128 old = load16(c, to + 16 * q);
            for (unsigned lane = 0; lane < 4; ++lane) {
                if (s.kind == '*') out[q]._u32[lane] = spu_sf_mul(out[q]._u32[lane], in[q]._u32[lane]);
                if (s.kind == '+') out[q]._u32[lane] = spu_sf_madd(out[q]._u32[lane], in[q]._u32[lane], old._u32[lane], 0);
            }
        }
        for (unsigned q = 0; q < 8; ++q) {
            store16(c, to + 16 * q, out[q]);
            c->gpr[24 + q] = out[q];
            if (s.input) c->gpr[32 + q] = in[q];
        }
        if (s.input) add_to(c, s.input, 128);
        add_to(c, s.output, 128);
        if (!address_counts) add_to(c, s.counter, 8);
    } while (word(c, s.counter) != (s.end ? word(c, s.end) : 256));
    c->pc = 0x9000;
    g_spu_trampoline_fn = after_loop;
}

//    name  kind input output base value counter end
#define LOOPS(X) \
    X(b3c8, '+', 20, 18, 0, 19, 21, 0) X(b230, '+', 20, 18, 0, 19, 21, 0) X(b6a8, '+', 19, 18, 0, 20, 21, 0) \
    X(b9e0, '+', 19, 18, 0, 20, 21, 0) X(bd18, '+', 19, 18, 0, 20, 21, 0) X(cbd0, '+', 19, 18, 0, 21, 20, 0) \
    X(cf18, '+', 20, 18, 0, 19, 22, 0) X(afb0, '*', 12, 11, 0, 19, 13, 0) X(cb28, '*', 12, 11, 0, 19, 13, 0) \
    X(aee8, '=', 10, 11, 0, 0, 10, 12) X(c8a8, '=', 10, 11, 0, 0, 10, 80) X(c93c, '=', 11, 10, 0, 0, 10, 12) \
    X(c9d0, '=', 10, 11, 0, 0, 10, 80) X(ca6c, '=', 11, 10, 0, 0, 10, 12) X(40e0, '=', 10, 11, 0, 0, 10, 12) \
    X(425c, '=', 10, 11, 0, 0, 10, 12) X(7e48, '0', 0, 6, 7, 5, 6, 8) X(b918, '0', 0, 3, 0, 4, 5, 6) \
    X(bc58, '0', 0, 4, 0, 5, 6, 7)
#define X(name, ...) \
    extern "C" void game_original_mixer_##name(spu_context*); \
    extern "C" void motorstorm_mixer_##name(spu_context*); \
    static const Shape shape_##name = {#name, game_original_mixer_##name, motorstorm_mixer_##name, __VA_ARGS__}; \
    extern "C" void game_original_mixer_##name(spu_context* c) { lifted_loop(c, shape_##name); }
LOOPS(X)
#undef X
static const Shape* const all_shapes[] = {
#define X(name, ...) &shape_##name,
    LOOPS(X)
#undef X
};

// The volume of a voice, in parts that name the next part: a channel, a gain, a pass (0x4450).
extern "C" void spu_0000_at_00EDE500_spu_func_00004450(spu_context*);
extern "C" void game_original_mixer_4400(spu_context*);
extern "C" void motorstorm_mixer_4400(spu_context*);
static void go_to(spu_context* c, uint32_t pc, void (*part)(spu_context*)) {
    c->pc = pc;
    g_spu_trampoline_fn = part;
}
static void return_to_caller(spu_context* c) {
    c->pc = word(c, 0);
    if (!c->host_depth) g_spu_trampoline_fn = spu_indirect_branch;
}
static void envelope_gain(spu_context* c) {
    c->gpr[11] = c->gpr[14];
    set_all(c, 13, 0);
    c->gpr[2] = load16(c, word(c, 15));
    set_all(c, 12, c->gpr[2]._u32[word(c, 15) / 4 % 4]);
    go_to(c, 0x4450, spu_0000_at_00EDE500_spu_func_00004450);
}
static void envelope_channel(spu_context* c) {
    c->gpr[14] = c->gpr[19];
    for (unsigned lane = 0; lane < 4; ++lane) c->gpr[14]._u32[lane] += c->gpr[21]._u32[lane];
    set_all(c, 15, 0x3cd00);
    go_to(c, 0x4438, envelope_gain);
}
extern "C" void spu_0000_at_00EDE500_spu_func_00004450(spu_context* c) {
    u128 out[8];
    for (unsigned q = 0; q < 8; ++q) {
        out[q] = load16(c, word(c, 11) + 16 * q);
        for (unsigned lane = 0; lane < 4; ++lane) out[q]._u32[lane] = spu_sf_mul(out[q]._u32[lane], c->gpr[12]._u32[lane]);
    }
    for (unsigned q = 0; q < 8; ++q) {
        store16(c, word(c, 11) + 16 * q, out[q]);
        c->gpr[2 + q] = out[q];
    }
    add_to(c, 13, 8);
    set_all(c, 10, word(c, 13) == 32 ? ~0u : 0);
    add_to(c, 11, 128);
    if (word(c, 13) != 32) return go_to(c, 0x4450, spu_0000_at_00EDE500_spu_func_00004450);
    add_to(c, 15, 4);
    for (unsigned lane = 0; lane < 4; ++lane) c->gpr[14]._u32[lane] += c->gpr[17]._u32[lane];
    if (word(c, 15) != word(c, 18)) return go_to(c, 0x4438, envelope_gain);
    add_to(c, 20, 1);
    for (unsigned lane = 0; lane < 4; ++lane) c->gpr[19]._u32[lane] += c->gpr[22]._u32[lane];
    c->gpr[2] = load16(c, 0x2eba0);
    if (c->ls[0x2eba1] > word(c, 20)) return go_to(c, 0x4430, envelope_channel);
    return_to_caller(c);
}
extern "C" void game_original_mixer_4400(spu_context* c) {
    c->gpr[21] = c->gpr[3];
    set_all(c, 2, c->ls[0x2eba1]);
    if (!c->ls[0x2eba1]) return return_to_caller(c);
    set_all(c, 20, 0);
    set_all(c, 19, 0);
    set_all(c, 18, 0x3cd20);
    set_all(c, 16, 0x10203);
    set_all(c, 17, 512);
    set_all(c, 22, 4096);
    go_to(c, 0x4430, envelope_channel);
}
// The loop of the runtime that calls the next part. An interrupt can come between two parts.
static void drain(spu_context* c) {
    for (unsigned parts = 0; const auto part = g_spu_trampoline_fn; ++parts) {
        if (parts > 20000) fail("4400", "the function does not end", parts);
        g_spu_trampoline_fn = nullptr;
        if (c->int_enable && (c->event_status & c->event_mask)) add_to(c, 120, 1);
        if (lockstep) add_to(c, 119, 1);
        part(c);
    }
}

// The race filter: one channel, 512 samples for each of the two functions. The three unused words of
// a register with an output hold other sums.
struct FilterShape {
    const char* name;
    void (*bound)(spu_context*);
    int counter, y1, y2;
    uint32_t offset;
    int fixed[7][2];
};
extern "C" void game_original_race_filter_2f210(spu_context*);
extern "C" void game_original_race_filter_2f4f0(spu_context*);
extern "C" void motorstorm_race_filter_2f210(spu_context*);
extern "C" void motorstorm_race_filter_2f4f0(spu_context*);
static const FilterShape filter_shapes[] = {
    {"2f210", motorstorm_race_filter_2f210, 42, 27, 39, 0,
     {{38, 4}, {37, 8}, {36, 12}, {34, 20}, {41, 24}, {40, 28}, {43, 512}}},
    {"2f4f0", motorstorm_race_filter_2f4f0, 41, 28, 40, 2048,
     {{39, 2052}, {38, 2056}, {37, 2060}, {36, 2068}, {26, 2072}, {25, 2076}, {44, 1024}}}};
static u128 turned(const spu_context* c, uint32_t address) {
    const u128 value = load16(c, address);
    u128 result;
    for (unsigned lane = 0; lane < 4; ++lane) result._u32[lane] = value._u32[(lane + address / 4) & 3];
    return result;
}
static void lifted_filter(spu_context* c, const FilterShape& s) {
    unsigned passes = 0;
    do {
        if (++passes > 6000) fail(s.name, "the loop does not end", passes);
        const uint32_t from = word(c, 17) + word(c, s.fixed[0][0]) - 4, to = word(c, 16) + word(c, s.fixed[0][0]) - 4;
        u128 x[8];
        static const int offset_of[8] = {-1, 0, 1, 2, -1, 3, 4, 5}; // samples 0 and 4 have no register
        for (int i = 0; i < 8; ++i) {
            const int reg = offset_of[i];
            const uint32_t at = reg < 0 ? word(c, 17) + s.offset + 4 * i : word(c, 17) + word(c, s.fixed[reg][0]);
            x[i] = turned(c, at);
        }
        for (unsigned i = 0; i < 8; ++i) {
            u128 sum;
            for (unsigned lane = 0; lane < 4; ++lane) {
                sum._u32[lane] = spu_sf_mul(c->gpr[22]._u32[lane], x[i]._u32[lane]);
                sum._u32[lane] = spu_sf_madd(c->gpr[24]._u32[lane], c->gpr[20]._u32[lane], sum._u32[lane], 0);
                sum._u32[lane] = spu_sf_madd(c->gpr[31]._u32[lane], c->gpr[19]._u32[lane], sum._u32[lane], 0);
                sum._u32[lane] = spu_sf_madd(c->gpr[s.y1]._u32[lane], c->gpr[18]._u32[lane], sum._u32[lane], 0);
                sum._u32[lane] = spu_sf_madd(c->gpr[s.y2]._u32[lane], c->gpr[21]._u32[lane], sum._u32[lane], 0);
            }
            if (other_effect) sum = x[i];
            c->gpr[31] = c->gpr[24];
            c->gpr[24] = x[i];
            c->gpr[s.y2] = c->gpr[s.y1];
            c->gpr[s.y1] = sum;
            put(c->ls + ((to + 4 * i) & 0x3ffff), sum._u32[0]);
        }
        lifted_stores += 8;
        // The program reads the last two inputs again after it wrote.
        c->gpr[24] = turned(c, from + 28);
        c->gpr[31] = turned(c, from + 24);
        add_to(c, 17, 32);
        add_to(c, 16, 32);
        add_to(c, s.counter, 8);
    } while (word(c, s.counter) != word(c, s.fixed[6][0]));
    // The lines after the loop: they store the state and start a transfer.
    const int state[4] = {24, 31, s.y1, s.y2};
    for (unsigned i = 0; i < 4; ++i) put(c->ls + 0x3e0c0 + 4 * i, word(c, state[i]));
    if (s.y1 != 28) {
        c->gpr[28] = c->gpr[s.y1];
        c->gpr[40] = c->gpr[s.y2];
    }
    ++transfers;
    go_to(c, 0x9000, after_loop);
}
extern "C" void game_original_race_filter_2f210(spu_context* c) { lifted_filter(c, filter_shapes[0]); }
extern "C" void game_original_race_filter_2f4f0(spu_context* c) { lifted_filter(c, filter_shapes[1]); }

// ---- The comparison of both forms ---------------------------------------------------------------------

using Context = std::unique_ptr<spu_context>;
static Context make() {
    Context c = std::make_unique<spu_context>();
    spu_context_init(c.get(), 1);
    c->status = SPU_STATUS_RUNNING;
    c->image_id = 1;
    c->host_depth = 1;
    return c;
}
static void copy_context(spu_context* to, const spu_context* from) {
    std::memcpy(static_cast<void*>(to), from, sizeof *to);
    to->ls = to->ls_store;
}
static void compare(const char* name, unsigned round, spu_context* lifted, spu_context* bound) {
    bound->ls = lifted->ls;
    const bool same = !std::memcmp(lifted, bound, sizeof *lifted);
    bound->ls = bound->ls_store;
    if (same) return;
    for (int reg = 0; reg < 128; ++reg)
        for (int lane = 0; lane < 4; ++lane)
            if (lifted->gpr[reg]._u32[lane] != bound->gpr[reg]._u32[lane])
                std::printf("r%d word %d: %08x %08x\n", reg, lane, lifted->gpr[reg]._u32[lane], bound->gpr[reg]._u32[lane]);
    unsigned shown = 0;
    for (uint32_t at = 0; at < SPU_LS_SIZE && shown < 8; at += 4)
        if (get(lifted->ls + at) != get(bound->ls + at) && ++shown)
            std::printf("memory %05x: %08x %08x\n", at, get(lifted->ls + at), get(bound->ls + at));
    fail(name, "the contexts differ", round);
}
static void random_registers(spu_context* c) {
    for (int reg = 2; reg < 118; ++reg)
        for (auto& lane : c->gpr[reg]._u32) lane = next();
}

enum Mode { lifted_only, shadow, native };
static Mode mode;

static void check_loops() {
    const Context start = make(), lifted = make(), bound = make(), plan = make();
    for (const Shape* shape : all_shapes) {
        const Shape& s = *shape;
        for (unsigned round = 0; round < 500; ++round) {
            spu_context* const c = start.get();
            random_registers(c);
            const unsigned kind = (round >> 1) % shapes;
            uint32_t passes = round % 4 ? 32 : 1 + below(32);
            if (s.end && round % 7 == 3) passes = 1 + below(300);
            const bool too_many = s.end && round % 167 == 100; // more than the local store holds
            if (too_many) passes = 2049 + below(100);
            const uint32_t bytes = passes * 128;
            uint32_t input = 0x10000 + 16 * below(0x800), output = 0x20000 + 16 * below(0x800);
            bool refused = false; // the lifted loop has to do all
            c->policy_mode = 0;
            c->image_id = 1;
            g_spu_ls_gate = round % 41 == 9 ? 8 : -int(round & 1);
            refused = g_spu_ls_gate > 0 || too_many;
            switch (round % 23) {
            case 1: output = input; break;
            case 2: output = input + 16 * below(300); break;
            case 3: output = input - 16 * below(300); break;
            case 4: output = SPU_LS_SIZE - bytes; break;                       // up to the end
            case 5: output = SPU_LS_SIZE - bytes + 16 * (1 + below(8)); refused = true; break; // over the end
            case 6: output += 4 * (1 + below(3)); refused = true; break;       // the program cuts the address
            case 7: if (s.input) { input += 8; refused = true; } break;
            case 8: output += SPU_LS_SIZE * (1 + below(3)); refused = true; break;
            case 9:                                                            // over the store with a side effect
                output = 0x12f0 - 16 * below(bytes / 16);
                c->policy_mode = 1;
                c->image_id = 200;
                refused = true;
                break;
            case 10:                                                           // up to that store
                output = 0x12f0 - bytes;
                c->policy_mode = 1;
                c->image_id = 200;
                refused = refused || bytes > 0x12f0;
                break;
            default: break;
            }
            for (uint32_t i = 0; i < 0xa000; i += 4) {
                put(c->ls + ((input + i) & 0x3fffc), sample(kind));
                if (i < bytes) put(c->ls + ((output + i) & 0x3fffc), sample(kind));
            }
            const uint32_t same = factor(round);
            if (s.value) for (auto& lane : c->gpr[s.value]._u32) lane = below(5) ? same : factor(next());
            // The registers at the head of the loop.
            uint32_t count_from = 0;
            if (s.input) set_all(c, s.input, input);
            set_all(c, s.output, output);
            if (s.base) {
                set_all(c, s.output, count_from = 128 * below(64));
                set_all(c, s.base, output - count_from);
            }
            if (s.counter == s.output && !s.base) count_from = output;
            else if (s.counter == s.input) count_from = input;
            else if (s.counter != s.output) set_all(c, s.counter, count_from = s.end ? 8 * below(99) : 256 - 8 * passes);
            const uint32_t step = s.counter == s.input || s.counter == s.output ? 128 : 8;
            if (s.end) set_all(c, s.end, count_from + step * passes);
            // How far the native part comes, by the reference.
            uint32_t native_passes = 0;
            if (!refused) {
                copy_context(plan.get(), c);
                while (native_passes + 1 < passes &&
                       reference_pass(s.kind, plan->ls + output + native_passes * 128, plan->ls + input + native_passes * 128,
                                      s.value ? c->gpr[s.value]._u32 : nullptr)) ++native_passes;
            }
            copy_context(lifted.get(), c);
            copy_context(bound.get(), c);
            s.lifted(lifted.get());
            const auto lifted_next = g_spu_trampoline_fn;
            g_spu_trampoline_fn = nullptr;
            lifted_stores = 0;
            s.bound(bound.get());
            if (g_spu_trampoline_fn != lifted_next) fail(s.name, "another part follows", round);
            g_spu_trampoline_fn = nullptr;
            compare(s.name, round, lifted.get(), bound.get());
            if (mode != shadow && lifted_stores != 8 * (passes - (mode == native ? native_passes : 0)))
                fail(s.name, "the lifted loop did not do the rest of the passes", round);
        }
    }
    g_spu_ls_gate = 0;
}

static void check_envelope() {
    const Context start = make(), lifted = make(), bound = make(), plan = make();
    for (unsigned round = 0; round < 700; ++round) {
        spu_context* const c = start.get();
        random_registers(c);
        const uint32_t channels = round % 12 == 11 ? 0 : 1 + below(8), bytes = channels * 4096;
        uint32_t samples = 0x12000 + 16 * below(0x1000);
        bool refused = !channels;
        c->int_enable = c->event_status = c->event_mask = 0;
        lockstep = 0;
        switch (round % 19) {
        case 1: samples += 4; refused = true; break;
        case 2: samples = 0x2eba0 - 16 * below(bytes / 16 + 1) ; refused = refused || samples + bytes > 0x2eba0; break;
        case 3: samples = 0x3cd10 - 16 * below(bytes / 16 + 1); refused = refused || samples + bytes > 0x3cd00; break;
        case 4: samples = SPU_LS_SIZE - bytes; refused = refused || samples < 0x3cd20; break;
        case 5: samples = SPU_LS_SIZE - bytes + 128; refused = true; break;
        case 6: c->int_enable = c->event_status = c->event_mask = 1; refused = true; break;
        case 7: lockstep = 1; refused = true; break;
        default: break;
        }
        for (uint32_t i = 0; i < bytes; i += 4) put(c->ls + ((samples + i) & 0x3fffc), sample(round % shapes));
        for (unsigned i = 0; i < 8; ++i) put(c->ls + 0x3cd00 + 4 * i, round % 3 ? ordinary(2) : factor(next()));
        c->ls[0x2eba1] = uint8_t(channels);
        set_all(c, 0, 0x8cf0);
        for (auto& lane : c->gpr[3]._u32) lane = next();
        c->gpr[3]._u32[0] = samples;
        uint32_t native_passes = 0;
        if (!refused) {
            copy_context(plan.get(), c);
            for (; native_passes + 1 < channels * 32; ++native_passes) {
                const uint32_t gain = get(plan->ls + 0x3cd00 + 4 * (native_passes / 4 % 8)), value[4] = {gain, gain, gain, gain};
                uint8_t* const at = plan->ls + samples + native_passes * 128;
                if (!reference_pass('*', at, at, value)) break;
            }
        }
        copy_context(lifted.get(), c);
        copy_context(bound.get(), c);
        lifted_stores = 0;
        game_original_mixer_4400(lifted.get());
        drain(lifted.get());
        const unsigned all_stores = lifted_stores; // the samples can cover the number of channels
        lifted_stores = 0;
        motorstorm_mixer_4400(bound.get());
        drain(bound.get());
        compare("4400", round, lifted.get(), bound.get());
        if (mode != shadow && lifted_stores != all_stores - 8 * (mode == native ? native_passes : 0))
            fail("4400", "the lifted code did not do the rest of the passes", round);
    }
    lockstep = 0;
}

static void check_filter() {
    const Context start = make(), lifted = make(), bound = make(), plan = make();
    for (unsigned round = 0; round < 1600; ++round) {
        const FilterShape& s = filter_shapes[round & 1];
        spu_context* const c = start.get();
        random_registers(c);
        for (unsigned i = 0; i < 0x740; ++i) c->ls[0x2f000 + i] = uint8_t(i * 7 + 3); // the authored module
        for (const auto& fixed : s.fixed) set_all(c, fixed[0], uint32_t(fixed[1]));
        const uint32_t passes = round % 4 ? 64 : 1 + below(64), bytes = passes * 32;
        uint32_t source = 0x12a00, target = 0x13a00;
        bool refused = false;
        other_effect = false;
        g_spu_ls_gate = 0;
        switch (round % 37) {
        case 1: target = source; refused = true; break;
        case 2: target = source + 16 * below(passes * 2); refused = true; break;
        case 3: target = source + bytes; break;
        case 4: target = source + 4; refused = true; break;
        case 5: source += 8; refused = true; break;
        case 6: target = SPU_LS_SIZE - s.offset - bytes; break;
        case 7: target = SPU_LS_SIZE - s.offset - bytes + 16; refused = true; break;
        case 8: c->ls[0x2f000 + below(0x740)] ^= uint8_t(1 + below(255)); refused = other_effect = true; break;
        case 9: g_spu_ls_gate = 1; refused = true; break;
        case 10: { // other offsets
            const auto& fixed = s.fixed[below(6)];
            set_all(c, fixed[0], uint32_t(fixed[1]) + 4);
            refused = true;
            break;
        }
        default: break;
        }
        const unsigned kind = (round >> 1) % shapes;
        for (uint32_t i = 0; i < bytes; i += 4) put(c->ls + ((source + s.offset + i) & 0x3ffff), sample(kind));
        set_all(c, 17, source);
        set_all(c, 16, target);
        set_all(c, s.counter, uint32_t(s.fixed[6][1]) - 8 * passes);
        static const int registers[9] = {22, 20, 19, 18, 21, 24, 31, 0, 0};
        uint32_t state[9];
        for (unsigned i = 0; i < 9; ++i) {
            const int reg = i < 7 ? registers[i] : i == 7 ? s.y1 : s.y2;
            for (auto& lane : c->gpr[reg]._u32) lane = i < 5 ? ordinary(round % 5 ? 0.9f : 2.5f) : sample(kind);
            if (round % 11 == 10 && !below(4)) c->gpr[reg]._u32[0] = special();
            state[i] = word(c, reg);
        }
        uint32_t native_passes = 0;
        if (!refused) {
            copy_context(plan.get(), c);
            native_passes = reference_filter(plan->ls + target + s.offset, plan->ls + source + s.offset, state, passes - 1);
        }
        copy_context(lifted.get(), c);
        copy_context(bound.get(), c);
        (round & 1 ? game_original_race_filter_2f4f0 : game_original_race_filter_2f210)(lifted.get());
        g_spu_trampoline_fn = nullptr;
        lifted_stores = transfers = 0;
        s.bound(bound.get());
        if (g_spu_trampoline_fn != after_loop) fail(s.name, "another part follows", round);
        g_spu_trampoline_fn = nullptr;
        // Three words of the registers with an output are not used and may differ.
        for (spu_context* on : {lifted.get(), bound.get()})
            for (const int reg : {27, 28, 39, 40})
                if (!other_effect && !refused)
                    for (unsigned lane = 1; lane < 4; ++lane) on->gpr[reg]._u32[lane] = 0;
        compare(s.name, round, lifted.get(), bound.get());
        if (transfers != 1) fail(s.name, "the lines after the loop did not run once", round);
        if (mode != shadow && lifted_stores != 8 * (passes - (mode == native ? native_passes : 0)))
            fail(s.name, "the lifted loop did not do the rest of the passes", round);
    }
    g_spu_ls_gate = 0;
}

// Four kinds of calls, 4096 each: 31 native passes, a stop after five, a refusal, 31 passes.
static void write_log() {
    const Context c = make();
    put(c->ls + 0x10000 + 5 * 128 + 60, 0x7f000000);
    c->ls[0x2eba1] = 1;
    for (unsigned i = 0; i < 4 * 4096; ++i) {
        const uint32_t input = 0x10000 + (i % 4 == 1 ? 0 : 0x1000), odd = i % 4 == 2 ? 4 : 0;
        for (const int reg : {10, 12, 20}) set_all(c.get(), reg, input);
        set_all(c.get(), 11, 0x14000 + odd);
        set_all(c.get(), 18, 0x15000);
        for (const int reg : {13, 21}) set_all(c.get(), reg, 0);
        set_all(c.get(), 19, bits_of(1));
        set_all(c.get(), 3, 0x16000);
        if (i % 4 == 0) motorstorm_mixer_b3c8(c.get());
        if (i % 4 == 1) motorstorm_mixer_afb0(c.get());
        if (i % 4 == 2) {
            set_all(c.get(), 12, input + 0x1000);
            motorstorm_mixer_aee8(c.get());
        }
        if (i % 4 == 3) {
            motorstorm_mixer_4400(c.get());
            drain(c.get());
        }
        g_spu_trampoline_fn = nullptr;
    }
}

int main(int argc, char** argv) {
    if (!supports_native_world_transforms()) {
        std::printf("this processor has no AVX2 or no FMA\n");
        return 77;
    }
    const char* const text = std::getenv("MS_NATIVE_MIXER_LOOPS");
    mode = !text || !std::strcmp(text, "0") ? lifted_only : !std::strcmp(text, "1") ? native : shadow;
    const char* const what = argc > 1 ? argv[1] : "";
    if (!std::strcmp(what, "core")) check_core();
    else if (!std::strcmp(what, "bound")) {
        check_loops();
        check_envelope();
        check_filter();
    } else if (!std::strcmp(what, "log")) write_log();
    else return 2;
    std::printf("mixer loops: passed %s\n", what);
    return 0;
}

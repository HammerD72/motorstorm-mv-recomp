// Runs the production adapter of the mixer transforms (src/motorstorm/mixer_transform_adapter.cpp)
// against a stand-in for the lifted code. scripts/check_mixer_transform.py builds and runs it.
//
// The stand-in uses the plain form of mixer_transform_reference.h and writes down what the
// program leaves in its stack, its pointers and its registers. After a native call the whole
// context must be equal. In every state that the native form is not made for, the stand-in must be
// called once and must get the context as it was.
//
// Arguments: native | shadow | original | none (a processor without AVX2), or a fault that the
// stand-in makes in shadow mode: in a register, in the local store or in another field.
#include "mixer_transform_reference.h"
#include "spu_context.h"
#include "spu_helpers.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>

using reference::Store;
using reference::Word;
using namespace motorstorm::game;

extern "C" {
void motorstorm_mixer_forward(spu_context*);
void motorstorm_mixer_inverse(spu_context*);
}

namespace {

const char* g_case = "start";
[[noreturn]] void fail(const char* text, unsigned place = 0) {
    std::fprintf(stderr, "FAIL %s: %s (%X)\n", g_case, text, place);
    std::exit(1);
}
#define CHECK(condition) do { if (!(condition)) fail(#condition); } while (0)

std::uint64_t g_seed = 0x2545f4914f6cdd1dull;
Word random_word() {
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 7;
    g_seed ^= g_seed << 17;
    return Word(g_seed >> 21);
}

std::string g_fault;         // the fault of the stand-in, or empty
bool g_native = false;       // the native form runs on the context
unsigned g_lifted = 0;       // calls of the stand-in
bool g_only_record = false;  // the stand-in returns at once
const spu_context* g_entry = nullptr; // what it has to get
bool g_code_good = true, g_observed = false, g_lockstep = false;
unsigned g_comparisons = 0;

constexpr Word kLink = 0xb5a4;
constexpr Word kFlag = 0x3c998, kCount = 0x2eba0;

Store store_of(spu_context* ctx) { return Store{ctx->ls}; }
u128 four(Word a, Word b, Word c, Word d) {
    u128 r;
    const Word w[] = {a, b, c, d};
    for (int i = 0; i < 4; ++i) r._u32[i] = w[i];
    return r;
}
u128 every(Word value) { return four(value, value, value, value); }
u128 front(Word value) { return four(value, 0, 0, 0); }
u128 plus(const u128& a, Word b) { return four(a._u32[0] + b, a._u32[1] + b, a._u32[2] + b, a._u32[3] + b); }
u128 plus(const u128& a, const u128& b) {
    return four(a._u32[0] + b._u32[0], a._u32[1] + b._u32[1], a._u32[2] + b._u32[2], a._u32[3] + b._u32[3]);
}
u128 at(spu_context* ctx, Word address) {
    const Store s = store_of(ctx);
    return four(s.get(address), s.get(address + 4), s.get(address + 8), s.get(address + 12));
}
void put(spu_context* ctx, Word address, const u128& value) {
    for (Word i = 0; i < 4; ++i) store_of(ctx).put(address + 4 * i, value._u32[i]);
}
float reciprocal_of(spu_context* ctx, Word i) {
    const u128 window = every(store_of(ctx).get(kMixerWindow + 4 * i));
    const Word value = spu_fi(window, spu_frest(window))._u32[0];
    float result;
    std::memcpy(&result, &value, 4);
    return result;
}

// The quadword that a column of the last pair gets by the exchange, or holds before it.
u128 after_exchange(const reference::Column& other, Word quarter) {
    constexpr Word middle[] = {0, 2, 1, 3};
    return four(other.value[0][middle[quarter]], other.value[2][middle[quarter]], other.value[1][middle[quarter]],
                other.value[3][middle[quarter]]);
}
u128 in_quarter(const reference::Column& column, Word quarter) {
    const Word(&v)[4] = column.value[quarter];
    return four(v[0], v[1], v[2], v[3]);
}

// Registers 17 to 38 after the exchange. a and b point to the arrays that the transform calls so.
void exchange_registers(spu_context* ctx, const u128& a, const u128& b, const reference::LastPair& last) {
    u128* const r = ctx->gpr;
    const Store s = store_of(ctx);
    const auto &first_a = last.column[0][0], &first_b = last.column[0][1], &second_a = last.column[1][0], &second_b = last.column[1][1];
    const auto number = [&](Word i) { return s.get(kMixerOrder + 272 + 4 * (i & 3)) * 16; };
    r[17] = plus(b, four(number(2), number(3), number(4), number(5)));
    r[18] = plus(a, four(number(3), number(4), number(5), number(6)));
    r[19] = plus(b, four(number(3), number(4), number(5), number(6)));
    r[20] = after_exchange(second_a, 3);
    r[21] = four(second_b.value[1][0], second_b.value[3][0], second_b.value[1][1], second_b.value[3][1]);
    r[22] = b;
    r[23] = a;
    r[24] = after_exchange(second_b, 0);
    r[25] = four(first_a.value[1][0], first_a.value[3][0], first_a.value[1][1], first_a.value[3][1]);
    r[26] = in_quarter(first_b, 3);
    r[27] = after_exchange(second_a, 0);
    r[28] = in_quarter(first_b, 2);
    r[29] = every(0xffffffffu);
    for (Word i = 0; i < 4; ++i) r[33 - i] = at(ctx, 0xf0a0 + 16 * i);
    r[34] = b;
    r[35] = a;
    r[36] = every(0x105a0);
    r[37] = every(4);
    r[38] = every(0x105a0);
}

void rest_of_forward(spu_context* ctx) {
    u128* const r = ctx->gpr;
    const Store s = store_of(ctx);
    const u128 link = r[0], stack = r[1], input = r[3], output = r[4], work = r[5];
    const int channel = r[6]._s32[0];
    const Word frame = stack._u32[0];
    put(ctx, frame - 0x10, r[80]);
    put(ctx, frame + 0x10, link);
    put(ctx, frame - 0x30, stack);
    put(ctx, frame - 0x20, front(0x6f5c));
    put(ctx, frame - 0x50, plus(stack, Word(-48)));
    put(ctx, 0x12160, work);
    put(ctx, 0x12770, input);
    if (channel >= 0 && s.get(kFlag) != 0 && ctx->ls[kCount + 1] == channel + 1) s.put(kFlag, 0);
    const auto last = reference::forward(s, input._u32[0], output._u32[0], work._u32[0], channel != -1);
    exchange_registers(ctx, input, work, last);
    const Word block = output._u32[0] + 0xf80, imaginary = work._u32[0] + 0x7c0;
    r[2] = at(ctx, imaginary + 0x20);
    r[3] = at(ctx, block + 0x30);
    r[4] = at(ctx, block + 0x20);
    r[5] = at(ctx, block + 0x40);
    r[6] = at(ctx, block);
    r[7] = at(ctx, block + 0x60);
    r[8] = at(ctx, imaginary + 0x10);
    r[9] = at(ctx, block + 0x50);
    r[10] = at(ctx, imaginary);
    r[11] = at(ctx, block + 0x10);
    r[12] = at(ctx, block + 0x70);
    r[13] = every(0xffffffffu);
    r[14] = plus(output, 4096);
    r[15] = every(2048);
    r[16] = at(ctx, 0xf1a0);
    r[17] = at(ctx, 0xf190);
    r[18] = work;
    r[19] = input;
    r[20] = every(2048);
    SPU_RET(ctx);
}

void division_registers(spu_context* ctx, const u128& output, const u128& work) {
    u128* const r = ctx->gpr;
    const Store s = store_of(ctx);
    const auto place = [](Word quadword, Word value) { return 4 * (992 + 4 * quadword + value); };
    const auto window = [&](Word k, Word i) { return s.get(kMixerWindow + place(k, i)); };
    const auto value = [&](Word k, Word i) { return reference::multiply(s.get(work._u32[0] + place(k, i)), reference::kScale); };
    const auto inverse = [&](Word k) {
        const float number = reciprocal_of(ctx, 992 + 4 * k + 3);
        Word result;
        std::memcpy(&result, &number, 4);
        return result;
    };
    for (Word i = 2; i < 56; ++i) r[i] = every(0xdeadbeefu); // every one is written below
    const struct { Word index; char what; Word quadword; } left[] = {
        {38, 'w', 0}, {31, 'w', 1}, {32, 'w', 2}, {33, 'w', 3}, {8, 'w', 3}, {34, 'w', 4}, {9, 'w', 4}, {35, 'w', 5},
        {10, 'w', 5}, {36, 'w', 6}, {11, 'w', 6}, {37, 'w', 7}, {12, 'w', 7}, {16, 'v', 2}, {17, 'v', 3}, {13, 'v', 4},
        {14, 'v', 5}, {15, 'v', 6}, {18, 'v', 7}, {23, 'v', 7}, {19, 'p', 2}, {21, 'p', 3}, {24, 'p', 4}, {39, 'p', 5},
        {42, 'p', 6}, {44, 'p', 7}, {20, 'r', 3}, {22, 'r', 4}, {30, 'r', 5}, {40, 'r', 6}, {43, 'r', 7}, {27, 'o', 0},
        {28, 'o', 1}, {29, 'o', 2}, {25, 'o', 3}, {26, 'o', 4}, {5, 'o', 5}, {4, 'o', 6}, {3, 'o', 7}, {7, 'l', 5}, {6, 'l', 7}};
    const Word none = spu_fi(every(0), spu_frest(every(0)))._u32[0];
    for (const auto& item : left) {
        const Word k = item.quadword;
        switch (item.what) {
        case 'w': r[item.index] = front(window(k, 3)); break;
        case 'v': r[item.index] = front(value(k, 3)); break;
        case 'p': r[item.index] = front(reference::multiply(value(k, 3), inverse(k))); break;
        case 'r': r[item.index] = four(inverse(k), none, none, none); break;
        case 'o': r[item.index] = at(ctx, output._u32[0] + place(k, 0)); break;
        case 'l': r[item.index] = front(s.get(output._u32[0] + place(k, 3))); break;
        }
    }
    r[2] = every(0xffffffffu);
    r[41] = plus(output, 4096);
    r[45] = four(value(7, 2), value(7, 3), 0, 0);
    r[46] = four(window(7, 2), window(7, 3), 0, 0);
    r[47] = work;
    r[48] = four(window(4, 1), window(4, 2), window(4, 3), 0);
    r[49] = every(kMixerWindow + 4096);
    r[51] = every(reference::kScale);
    r[55] = every(4096);
    // The masks that put a word into place 0, 1, 2 or 3 of a quadword, for a stack at a multiple of 16.
    const Word index[] = {54, 53, 52, 50};
    for (Word i = 0; i < 4; ++i) {
        r[index[i]] = four(0x10111213, 0x14151617, 0x18191a1b, 0x1c1d1e1f);
        r[index[i]]._u32[i] = 0x00010203;
    }
}

void rest_of_inverse(spu_context* ctx) {
    u128* const r = ctx->gpr;
    const Store s = store_of(ctx);
    const u128 link = r[0], stack = r[1], input = r[3], output = r[4], work = r[5], overlap = r[6];
    const Word frame = stack._u32[0];
    put(ctx, frame - 0x10, r[80]);
    put(ctx, frame - 0x20, r[81]);
    put(ctx, frame + 0x10, link);
    put(ctx, frame - 0x40, stack);
    put(ctx, frame - 0x30, front(0x666c));
    put(ctx, frame - 0x60, plus(stack, Word(-64)));
    put(ctx, 0x12770, work);
    put(ctx, 0x12160, plus(work, 4096));
    if (overlap._s32[0] == -1) {
        float reciprocal[1024];
        for (Word i = 0; i < 1024; ++i) reciprocal[i] = reciprocal_of(ctx, i);
        reference::inverse_window(s, input._u32[0], output._u32[0], work._u32[0], reciprocal);
        division_registers(ctx, output, work);
    } else {
        const Word end = overlap._u32[0] + 2048;
        const u128 old[] = {at(ctx, end - 64), at(ctx, end - 48), at(ctx, end - 32), at(ctx, end - 16)};
        const auto last = reference::inverse_overlap(s, input._u32[0], output._u32[0], work._u32[0], overlap._u32[0]);
        exchange_registers(ctx, plus(work, 4096), work, last);
        r[2] = plus(work, 1984);
        for (Word i = 0; i < 4; ++i) r[3 + i] = at(ctx, work._u32[0] + 4032 + 16 * i);
        r[7] = old[2];
        r[8] = old[3];
        r[9] = old[0];
        r[10] = old[1];
        r[11] = every(0xffffffffu);
        r[12] = plus(overlap, 2048);
        r[13] = plus(output, 2048);
        r[14] = every(2048);
        r[15] = every(reference::kScale);
        r[16] = every(2048);
        r[39] = r[40] = r[42] = every(reference::kSign);
        r[47] = work;
    }
    SPU_RET(ctx);
}

// The entry of the stand-in. Like the lifted one it returns after its first block, and the
// bracket of the caller runs the rest.
void enter_stand_in(spu_context* ctx, void (*rest)(spu_context*)) {
    ++g_lifted;
    if (g_only_record) {
        CHECK(g_entry && !std::memcmp(ctx, g_entry, sizeof *ctx)); // nothing was changed before
        g_spu_trampoline_fn = nullptr;
        SPU_RET(ctx);
    }
    ctx->pc = 0x6ea0;
    g_spu_trampoline_fn = rest;
    if (g_fault == "register") ctx->gpr[77]._u32[1] ^= 4;
    if (g_fault == "store") ctx->ls[0x3bff3] ^= 1;
    if (g_fault == "context") ctx->srr0 ^= 1;
}

} // namespace

extern "C" {
SPU_THREAD_LOCAL void (*g_spu_trampoline_fn)(spu_context*) = nullptr;
int g_spu_ls_watch_n = 0;
int spu_native_owned_observed(void) { return g_observed; }
int yz_lockstep_enabled(void) { return g_lockstep; }
void spu_indirect_branch(spu_context*) { fail("the resolver of the runtime ran"); }
void spu_ls_watch_slow(uint32_t, int, const uint8_t*, uint32_t, uint32_t) {}
void spu_pm_fill_note(spu_context*, uint32_t, const void*, const char*) {}
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
void spu_coh_notify_write(uint32_t) {}
uint8_t* vm_base = nullptr;
void spu_drain_call(spu_context* ctx, uint32_t return_pc) {
    while (g_spu_trampoline_fn) {
        void (*const next)(spu_context*) = g_spu_trampoline_fn;
        g_spu_trampoline_fn = nullptr;
        if (next == spu_indirect_branch && ctx->pc == return_pc) break;
        ++ctx->steps;
        next(ctx);
    }
    CHECK(ctx->pc == return_pc);
    ctx->drain_ret_pc = 0;
}
int game_mixer_transform_code_matches(const spu_context*) {
    ++g_comparisons;
    return g_code_good;
}
void game_original_mixer_forward(spu_context* ctx) { enter_stand_in(ctx, rest_of_forward); }
void game_original_mixer_inverse(spu_context* ctx) { enter_stand_in(ctx, rest_of_inverse); }
}

namespace {

struct Call {
    bool forward;
    Word input, output, work, last; // last: register 6
};
constexpr Call kVoice{true, 0x1aa00, 0x16a00, 0x18a00, 3}, kBus{true, 0x1ae00, 0x2ae00, 0x2be00, Word(-2)},
    kPlain{true, 0x1ae00, 0x2ae00, 0x2be00, Word(-1)}, kMaster{false, 0x24a00, 0x12a00, 0x16a00, 0x1ea00},
    kTime{false, 0x1ae00, 0x2ae00, 0x2be00, Word(-1)};
constexpr Word kStack = 0x3f400;

void fill(const Store& s, Word address, Word count, float scale) {
    for (Word i = 0; i < count; ++i) {
        const float value = scale * (float(random_word() & 0xffffff) / 8388608.0f - 1.0f);
        Word word;
        std::memcpy(&word, &value, 4);
        s.put(address + 4 * i, word);
    }
}

void make_program(spu_context* ctx) {
    const Store s = store_of(ctx);
    // Ordinary numbers everywhere: a call with a wrong address must not be refused for its values.
    for (Word i = 0; i < 0x40000; i += 4) s.put(i, (random_word() & 0x83ffffffu) | 0x3c000000u);
    const struct { Word address, size; } parts[] = {{kMixerFirst, 256}, {kMixerSecond, 64}, {kMixerThird, 16}, {kMixerFourth, 4}};
    const auto number = [&](Word address, double value) {
        const float f = float(value);
        Word word;
        std::memcpy(&word, &f, 4);
        s.put(address, word);
    };
    for (const auto& part : parts)
        for (Word row = 0; row < 6; ++row)
            for (Word i = 0; i < part.size; ++i) {
                const unsigned times[] = {1, 2, 3};
                const double angle = 6.283185307179586 * times[row / 2] * i / (4.0 * part.size);
                number(part.address + 4 * (row * part.size + i), row & 1 ? std::sin(angle) : std::cos(angle));
            }
    for (Word i = 0; i < 1024; ++i) number(kMixerWindow + 4 * i, 0.5 - 0.46 * std::cos(6.283185307179586 * i / 1024));
    // The pairs exchange a column number with the number that has its six bits in reverse order.
    // The last pair of the table has two different columns, so that a mix-up of them shows.
    Word pair = 0;
    for (Word i = 0; i < 64; ++i) {
        Word other = 0;
        for (Word bit = 0; bit < 6; ++bit) other |= (i >> bit & 1) << (5 - bit);
        if (other < i) continue;
        const Word place = (pair++ + 30) % 36;
        s.put(kMixerOrder + 8 * place, other);
        s.put(kMixerOrder + 8 * place + 4, i);
        CHECK(place != 35 || other != i);
    }
    CHECK(pair == 36);
    s.put(0xf180, kFlag);
}

std::unique_ptr<spu_context> g_context[2];
unsigned g_next = 0;

// A context ready for a call. Two objects take turns, so the adapter compares the program each time.
spu_context* prepare(const Call& call, float scale = 1.0f) {
    static std::unique_ptr<spu_context> program;
    if (!program) {
        program = std::make_unique<spu_context>();
        spu_context_init(program.get(), 1);
        program->image_id = 1;
        make_program(program.get());
        for (auto& context : g_context) context = std::make_unique<spu_context>();
    }
    spu_context* const ctx = g_context[g_next++ & 1].get();
    std::memcpy(ctx, program.get(), sizeof *ctx);
    ctx->ls = ctx->ls_store;
    ctx->status = g_next & 2 ? SPU_STATUS_RUNNING : SPU_STATUS_STOPPED;   // the game has both
    for (auto& r : ctx->gpr)
        for (auto& w : r._u32) w = random_word();
    const Word values[][2] = {{0, kLink}, {1, kStack}, {3, call.input}, {4, call.output}, {5, call.work}, {6, call.last}};
    for (const auto& v : values) ctx->gpr[v[0]]._u32[0] = v[1];
    ctx->pc = call.forward ? 0x6e40 : 0x6450;
    ctx->drain_ret_pc = kLink;
    ctx->host_depth = 1;
    ctx->steps = 5;
    const Store s = store_of(ctx);
    fill(s, call.input, 1024, scale);
    if (!call.forward && call.last != Word(-1)) fill(s, call.last, 512, scale);
    s.put(kFlag, random_word() & 1);
    ctx->ls[kCount + 1] = std::uint8_t(random_word() & 1 ? call.last + 1 : 8);
    return ctx;
}
void enter(spu_context* ctx, bool forward) { forward ? motorstorm_mixer_forward(ctx) : motorstorm_mixer_inverse(ctx); }

// Runs the adapter and the stand-in from one state and compares the contexts. `lifted`: how often
// the adapter has to call the stand-in. In shadow mode it does that on a copy of the context.
void compare(spu_context* ctx, const Call& call, unsigned lifted) {
    static auto expected = std::make_unique<spu_context>();
    std::memcpy(expected.get(), ctx, sizeof *ctx);
    expected->ls = expected->ls_store;
    const std::string fault = g_fault;
    g_fault.clear();
    enter_stand_in(expected.get(), call.forward ? rest_of_forward : rest_of_inverse);
    spu_drain_call(expected.get(), kLink);
    g_fault = fault;
    g_lifted = 0;
    enter(ctx, call.forward);
    if (g_native) {
        // The return of a lifted function: at depth 0 the resolver of the runtime goes on.
        CHECK(ctx->pc == kLink);
        CHECK(g_spu_trampoline_fn == (ctx->host_depth ? nullptr : spu_indirect_branch));
    }
    spu_drain_call(ctx, kLink);
    CHECK(g_lifted == lifted);
    expected->steps = ctx->steps;
    expected->ls = ctx->ls;
    for (unsigned i = 0; i < 128; ++i)
        if (std::memcmp(expected->gpr + i, ctx->gpr + i, 16)) fail("a register differs", i);
    for (unsigned i = 0; i < SPU_LS_SIZE; ++i)
        if (expected->ls_store[i] != ctx->ls_store[i]) fail("the local store differs", i);
    CHECK(!std::memcmp(expected.get(), ctx, sizeof *ctx));
}

const Call kCalls[] = {kVoice, kBus, kPlain, kMaster, kTime};

void equal_contexts(unsigned lifted) {
    g_case = "equal contexts";
    for (int round = 0; round < 40; ++round) {
        for (const Call& call : kCalls) {
            const float scales[] = {1.0f, 32768.0f, 1e-38f, 0.0f, 1e18f};
            spu_context* const ctx = prepare(call, scales[round % 5]);
            ctx->host_depth = round % 4 ? 1 : 0;
            // Interrupts are on and no event is pending, or they are off and one is pending.
            ctx->int_enable = round % 3 == 0;
            ctx->event_status = 2;
            ctx->event_mask = ctx->int_enable ? 5 : 7;
            compare(ctx, call, lifted);
        }
    }
    // Other places of the stack and of the buffers.
    g_case = "other places";
    for (const Word move : {0x10u, 0x7f0u}) {
        for (Call call : kCalls) {
            call.input += move;
            if (call.last < 0x40000 && !call.forward) call.last += move;
            spu_context* const ctx = prepare(call);
            ctx->gpr[1]._u32[0] = 0x3ffe0 - move;
            compare(ctx, call, lifted);
        }
    }
}

// The stand-in has to run with the unchanged context.
void refused(const char* name, const Call& call, const std::function<void(spu_context*)>& change) {
    static auto entry = std::make_unique<spu_context>();
    g_case = name;
    spu_context* const ctx = prepare(call);
    change(ctx);
    std::memcpy(entry.get(), ctx, sizeof *ctx);
    g_entry = entry.get();
    g_only_record = true;
    g_lifted = 0;
    enter(ctx, call.forward);
    CHECK(g_lifted == 1);
    g_only_record = false;
    g_spu_trampoline_fn = nullptr;
}

void pending(spu_context*) {}

void refusals() {
    static std::uint8_t other_store[SPU_LS_SIZE];
    for (const Call& call : kCalls) {
        refused("stopped", call, [](spu_context* c) { c->status = SPU_STATUS_STOPPED_BY_STOP; });
        refused("waiting", call, [](spu_context* c) { c->status = SPU_STATUS_RUNNING | SPU_STATUS_WAITING_CHANNEL; });
        refused("saved registers of an interrupt", call, [](spu_context* c) { c->irq_saved = 1; });
        refused("frame of an interrupt", call, [](spu_context* c) { c->irq_frame = c; });
        refused("pending interrupt", call, [](spu_context* c) { c->int_enable = 1; c->event_mask = c->event_status = 2; });
        refused("pending jump", call, [](spu_context*) { g_spu_trampoline_fn = pending; });
        refused("other local store", call, [](spu_context* c) {
            std::memcpy(other_store, c->ls_store, SPU_LS_SIZE);
            c->ls = other_store;
        });
        for (const unsigned r : {1u, 3u, 4u, 5u}) {
            refused("alignment", call, [=](spu_context* c) { c->gpr[r]._u32[0] += 8; });
            refused("address above the local store", call, [=](spu_context* c) { c->gpr[r]._u32[0] += SPU_LS_SIZE; });
            refused("address at the end", call, [=](spu_context* c) { c->gpr[r]._u32[0] = r == 1 ? 0x3fff0 : 0x3f810; });
            refused("tables", call, [=](spu_context* c) { c->gpr[r]._u32[0] = 0x12900; });
            refused("window", call, [=](spu_context* c) { c->gpr[r]._u32[0] = 0x3dd20; });
            refused("constants", call, [=](spu_context* c) { c->gpr[r]._u32[0] = 0xf1a0; });
        }
        refused("stack at the start", call, [](spu_context* c) { c->gpr[1]._u32[0] = 0x40; });
        refused("output in the input", call, [&](spu_context* c) { c->gpr[4]._u32[0] = call.input + 4080; });
        refused("input in the work array", call, [&](spu_context* c) { c->gpr[3]._u32[0] = call.work + 4080; });
        refused("output in the work array", call, [&](spu_context* c) { c->gpr[4]._u32[0] = call.work + 16; });
        refused("stack in the input", call, [&](spu_context* c) { c->gpr[1]._u32[0] = call.input + 4096 + 0x40; });
        refused("large value", call, [&](spu_context* c) { store_of(c).put(call.input + 4 * 777, 0xdf000000u); });
    }
    refused("imaginary part in the output", kMaster, [](spu_context* c) { c->gpr[4]._u32[0] = kMaster.work + 8176; });
    refused("overlap in the output", kMaster, [](spu_context* c) { c->gpr[6]._u32[0] = kMaster.output + 2032; });
    refused("overlap alignment", kMaster, [](spu_context* c) { c->gpr[6]._u32[0] += 4; });
    refused("large value in the overlap", kMaster, [](spu_context* c) { store_of(c).put(kMaster.last + 2044, 0x5f000000u); });
    refused("large value in the overlap, silent", kMaster, [](spu_context* c) {
        std::memset(c->ls + kMaster.input, 0, 4096);
        store_of(c).put(kMaster.last + 2044, 0x5f000000u);
    });
    refused("flag in the input", kVoice, [](spu_context* c) { store_of(c).put(0xf180, kVoice.input + 16); });
    refused("flag address", kVoice, [](spu_context* c) { store_of(c).put(0xf180, kFlag + 2); });
    refused("channel count in the work array", kVoice, [](spu_context* c) { c->gpr[5]._u32[0] = kCount - 4080; });

    // A diagnostic or another program. The comparison of the program finds them.
    refused("watch", kBus, [](spu_context*) { g_spu_ls_watch_n = 1; });
    g_spu_ls_watch_n = 0;
    refused("low read probe", kBus, [](spu_context*) { g_spu_ls_probe = 1; });
    g_spu_ls_probe = 0;
    refused("code watch", kBus, [](spu_context*) { g_spu_smc_watch = 1; });
    g_spu_smc_watch = 0;
    refused("observer", kBus, [](spu_context*) { g_observed = true; });
    g_observed = false;
    refused("lockstep", kBus, [](spu_context*) { g_lockstep = true; });
    g_lockstep = false;
    refused("other code", kBus, [](spu_context*) { g_code_good = false; });
    g_code_good = true;
    refused("factor", kBus, [](spu_context* c) { store_of(c).put(kMixerThird, 0x40400000u); });
    refused("pairs", kBus, [](spu_context* c) { store_of(c).put(kMixerOrder, 5); });
}

// The adapter compares the program at the first call of a context and at every 64th one.
void comparisons() {
    g_case = "comparisons";
    spu_context* const ctx = prepare(kBus);
    const auto saved = std::make_unique<spu_context>();
    std::memcpy(saved.get(), ctx, sizeof *ctx);
    const auto again = [&] {
        std::memcpy(ctx, saved.get(), sizeof *ctx);
        enter(ctx, true);
    };
    g_comparisons = 0;
    for (int i = 0; i < 129; ++i) again();
    CHECK(g_comparisons == 3); // calls 1, 65 and 129
    // A factor changes. After the next comparison the results follow it.
    store_of(saved.get()).put(kMixerSecond + 20, 0xbf000000u);
    for (int i = 0; i < 63; ++i) again();
    CHECK(g_comparisons == 3);
    std::memcpy(ctx, saved.get(), sizeof *ctx);
    compare(ctx, kBus, 0);
    CHECK(g_comparisons == 4);
}

} // namespace

int main(int, char** argv) {
    const std::string mode = argv[1];
    g_spu_ls_gate = 0; // the probes of the local store are read and off
    g_spu_ls_probe = g_spu_smc_watch = 0;
    g_native = mode == "native" || mode == "shadow";
    if (mode == "native") {
        equal_contexts(0);
        refusals();
        comparisons();
        // Up to the second line of the report.
        g_case = "report";
        const auto start = std::make_unique<spu_context>();
        spu_context* const ctx = prepare(kBus, 0.0f);
        std::memcpy(start.get(), ctx, sizeof *ctx);
        for (int i = 0; i < 65536; ++i) {
            for (const unsigned r : {0u, 1u, 3u, 4u, 5u, 6u}) ctx->gpr[r] = start->gpr[r];
            enter(ctx, true);
        }
    } else if (mode == "shadow") {
        equal_contexts(1);
        refusals();
    } else if (mode == "original" || mode == "none") {
        equal_contexts(1);
        CHECK(g_comparisons == 0);
    } else { // a fault of the stand-in: the adapter must end the program
        g_fault = mode;
        g_case = "fault";
        spu_context* const ctx = prepare(kMaster);
        enter(ctx, false);
        fail("the difference was not found");
    }
    std::printf("%s: contexts equal\n", mode.c_str());
    return 0;
}

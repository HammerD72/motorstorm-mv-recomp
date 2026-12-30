/* Native entries of the two Fourier transforms of the sound mixer (SPU image
   spu_0000_at_00EDE500): forward at LS 0x6E40, inverse at LS 0x6450.

   scripts/native_game_binding.py gives the lifted functions the names
   game_original_mixer_forward and game_original_mixer_inverse. Wrappers with the lifted
   names call the entries below. The arithmetic is in mixer_transform.cpp.

   A native transform leaves the state that the program leaves: the arrays, the pointers to the
   two work arrays, the stack words of the two frames, the flag word that the last channel
   clears, and all 128 registers. The program computes nothing with the scratch registers after
   a transform. But its debug print stores them on the stack, so they are kept too.

   The lifted code runs instead when the processor lacks AVX2 or FMA, and in each state that the
   native form is not made for. Nothing is changed before that is decided, so the lifted code
   starts from the state of the call.

   MS_NATIVE_MIXER_TRANSFORMS selects the mode. It is read once.
     0 or absent  the lifted code
     shadow       the native form, and the lifted code on a copy of the context. A difference is
                  an error and ends the program.
     1            the native form */
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "mixer_transform.h"
#include "native_cpu.h"
#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_lockstep.h"
#include "spu_native_owned.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <stdexcept>

extern "C" {
void game_original_mixer_forward(spu_context*);
void game_original_mixer_inverse(spu_context*);
void motorstorm_mixer_forward(spu_context*);
void motorstorm_mixer_inverse(spu_context*);
int game_mixer_transform_code_matches(const spu_context*);
}

namespace {
using namespace motorstorm::game;

enum class Mode { original, shadow, native };
struct Policy {
    Mode mode = Mode::original;
    bool cpu = false;
    Policy() {
        const char* const text = std::getenv("MS_NATIVE_MIXER_TRANSFORMS");
        if (!text || !std::strcmp(text, "0")) return;
        if (!std::strcmp(text, "shadow")) mode = Mode::shadow;
        else if (!std::strcmp(text, "1")) mode = Mode::native;
        else throw std::invalid_argument("MS_NATIVE_MIXER_TRANSFORMS must be 0, shadow or 1");
        cpu = supports_native_world_transforms();
        std::fprintf(stderr, "[native-mixer] mode=%s cpu=%d\n", text, int(cpu));
    }
};
const Policy& policy() {
    static const Policy value;
    return value;
}

// The game has one mixer thread, so a count needs no locked addition.
struct Count {
    std::atomic<unsigned long long> value{0};
    void add() { value.store(get() + 1, std::memory_order_relaxed); }
    unsigned long long get() const { return value.load(std::memory_order_relaxed); }
};
Count g_calls, g_forward, g_inverse, g_inverse_window, g_silent, g_compared, g_original;

// One line at the first call and then about every ten seconds of sound.
constexpr unsigned kCallsPerReport = 65536;
void report() {
    const auto calls = g_calls.get();
    if (calls != 1 && calls % kCallsPerReport != 0) return;
    std::fprintf(stderr, "[native-mixer] calls=%llu forward=%llu inverse=%llu inverse_window=%llu silent=%llu "
                 "compared=%llu original=%llu\n", calls, g_forward.get(), g_inverse.get(), g_inverse_window.get(),
                 g_silent.get(), g_compared.get(), g_original.get());
}
// The lifted code ran. One line for each change of the reason, 16 at most.
void report_original(const char* reason) {
    static std::atomic<const char*> last{nullptr};
    static std::atomic<unsigned> lines{0};
    g_original.add();
    if (last.exchange(reason) != reason && lines.fetch_add(1) < 16)
        std::fprintf(stderr, "[native-mixer] lifted code at call %llu: %s\n", g_calls.get(), reason);
}

constexpr std::uint32_t kPointerA = 0x12770, kPointerB = 0x12160; // where the program keeps its two array pointers
constexpr std::uint32_t kConstants = 0xf0a0, kConstantBytes = 0x110;
constexpr std::uint32_t kFlagPointer = 0xf180;   // points to the flag word
constexpr std::uint32_t kChannelCount = 0x2eba0; // byte 1 of this quadword is the number of channels

// What one thread keeps between two calls.
struct Mixer {
    MixerTables tables;
    std::uint8_t source[kMixerTableBytes]; // the bytes that the tables were read from
    bool tables_good = false;
    u128 constant[kConstantBytes / 16];    // the constants of the program
    u128 offset[2];                        // the last pair of columns as the program holds it
    std::uint32_t no_reciprocal;           // the reciprocal that the SPU gives for zero
    const spu_context* context = nullptr;  // the context of the last comparison
    const char* refusal = nullptr;         // the result of the last comparison
    unsigned calls_left = 0;               // calls until the next one
    Count* kind = nullptr;                 // what the last native transform was
    bool silent = false;                   // and whether its input was zero
    std::unique_ptr<spu_context> original, before; // the copies of the shadow mode
};
Mixer& mixer() {
    static thread_local std::unique_ptr<Mixer> value;
    if (!value) value = std::make_unique<Mixer>();
    return *value;
}

// The program writes its code, constants and tables only when it starts. They are compared at
// the first call of a context and then at every 64th call. That is about once per round of the
// mixer (512 samples). Other tables are read again.
constexpr unsigned kCallsPerComparison = 64;

const char* compare_program(const spu_context* ctx, Mixer& m) {
    if (g_spu_ls_gate < 0) spu_ls_gate_init();
    if (g_spu_ls_watch_n > 0 || g_spu_ls_probe > 0 || g_spu_smc_watch > 0 ||
        spu_native_owned_observed() || yz_lockstep_enabled()) return "a diagnostic follows the lifted code";
    if (!game_mixer_transform_code_matches(ctx)) return "code or constants";
    const std::uint8_t* old = m.source;
    bool same = m.tables_good;
    for (const auto& range : kMixerRanges) {
        same = same && !std::memcmp(ctx->ls + range.address, old, range.size);
        old += range.size;
    }
    if (same) return nullptr;
    std::uint8_t* copy = m.source;
    for (const auto& range : kMixerRanges) {
        std::memcpy(copy, ctx->ls + range.address, range.size);
        copy += range.size;
    }
    float reciprocal[1024];
    for (unsigned i = 0; i < 1024; i += 4) {
        const u128 window = spu_ls_read128(ctx, kMixerWindow + 4 * i);
        const u128 value = spu_fi(window, spu_frest(window));
        std::memcpy(reciprocal + i, &value, 16);
    }
    m.no_reciprocal = spu_fi(spu_zero(), spu_frest(spu_zero()))._u32[0];
    for (unsigned i = 0; i < kConstantBytes / 16; ++i) m.constant[i] = spu_ls_read128(ctx, kConstants + 16 * i);
    // The program loads a column number as the quadword around it, turned until the number is in
    // front, and shifts it to a byte offset. The last pair is in words 70 and 71 of the table.
    const u128 numbers = spu_ls_read128(ctx, kMixerOrder + 272);
    m.offset[0] = spu_shli(spu_rotqbyi(numbers, 8), 4);
    m.offset[1] = spu_shli(spu_rotqbyi(numbers, 12), 4);
    m.tables_good = read_mixer_tables(ctx->ls, reciprocal, m.tables);
    return m.tables_good ? nullptr : "tables";
}

const char* check_program(const spu_context* ctx, Mixer& m) {
    if (m.context == ctx && m.calls_left) {
        --m.calls_left;
    } else {
        m.context = ctx;
        m.calls_left = kCallsPerComparison - 1;
        m.refusal = compare_program(ctx, m);
    }
    return m.refusal;
}

// The lifted code tests for an interrupt at each of its jumps and would take a pending one inside
// the transform. One that arrives during a native transform is taken at the first jump after it,
// as if it had arrived a microsecond later.
const char* check_state(const spu_context* ctx) {
    if (ctx->ls != ctx->ls_store) return "local store outside of the context";
    if (ctx->status != SPU_STATUS_RUNNING) return "context not running";
    if (ctx->irq_frame || ctx->irq_saved) return "inside an interrupt";
    if (ctx->int_enable && (*static_cast<const volatile std::uint32_t*>(&ctx->event_status) & ctx->event_mask))
        return "interrupt pending";
    if (g_spu_trampoline_fn) return "jump pending";
    return nullptr;
}

// The areas of one call. Each must begin at a multiple of 16 and lie inside of the local store.
// None may touch another one, the constants or the tables.
class Areas {
public:
    void add(std::uint32_t address, std::uint32_t size) { areas_[count_++] = {address, size}; }
    bool good() const {
        static constexpr MixerRange fixed[] = {
            {kConstants, kConstantBytes}, {kMixerOrder, 0x12910 - kMixerOrder}, {kMixerWindow, 4096}};
        for (unsigned i = 0; i < count_; ++i) {
            const MixerRange& area = areas_[i];
            if (area.address & 15 || area.address > SPU_LS_SIZE - area.size) return false;
            for (const auto& other : fixed)
                if (touch(area, other)) return false;
            for (unsigned k = 0; k < i; ++k)
                if (touch(area, areas_[k])) return false;
        }
        return true;
    }

private:
    static bool touch(const MixerRange& a, const MixerRange& b) {
        return a.address < b.address + b.size && b.address < a.address + a.size;
    }
    MixerRange areas_[6];
    unsigned count_ = 0;
};

u128 words(float a, float b, float c, float d) {
    u128 result;
    result._f32[0] = a, result._f32[1] = b, result._f32[2] = c, result._f32[3] = d;
    return result;
}
u128 quadword(const float (&v)[4]) { return words(v[0], v[1], v[2], v[3]); }
// The exchange makes a quadword from value i of the four quarters of a column.
u128 across(const float (&quarter)[4][4], unsigned i) {
    return words(quarter[0][i], quarter[2][i], quarter[1][i], quarter[3][i]);
}

// The registers 17 to 38 after the exchange of the columns and the last stage. a and b are the
// pointers of the two work arrays.
void leave_exchange(spu_context* ctx, const Mixer& m, const u128& a, const u128& b, const MixerLastPair& last) {
    u128* const r = ctx->gpr;
    const auto &a0 = last.value[0][0], &b0 = last.value[0][1]; // the first column of the last pair
    const auto &a1 = last.value[1][0], &b1 = last.value[1][1]; // the second one
    r[17] = spu_a(b, m.offset[0]);
    r[18] = spu_a(a, m.offset[1]);
    r[19] = spu_a(b, m.offset[1]);
    r[20] = across(a1, 3);
    r[21] = words(b1[1][0], b1[3][0], b1[1][1], b1[3][1]);
    r[22] = r[34] = b;
    r[23] = r[35] = a;
    r[24] = across(b1, 0);
    r[25] = words(a0[1][0], a0[3][0], a0[1][1], a0[3][1]);
    r[26] = quadword(b0[3]);
    r[27] = across(a1, 0);
    r[28] = quadword(b0[2]);
    r[29] = spu_il(-1);
    r[30] = m.constant[3];
    r[31] = m.constant[2];
    r[32] = m.constant[1];
    r[33] = m.constant[0];
    r[36] = r[38] = spu_ila(kMixerOrder + 288);
    r[37] = spu_il(4);
}

// The registers 2 to 55 after the division by the window. The program divides the four values of a
// quadword one after the other. The registers hold what belongs to the last value of the last eight
// quadwords: the window, the value, its reciprocal, the product of these two and the result.
void leave_division(spu_context* ctx, const Mixer& m, const u128& output, const u128& work) {
    static constexpr std::uint8_t kWindow[] = {38, 31, 32, 33, 34, 35, 36, 37};
    static constexpr std::uint8_t kValue[] = {0, 0, 16, 17, 13, 14, 15, 18}; // 0: not kept
    static constexpr std::uint8_t kProduct[] = {0, 0, 19, 21, 24, 39, 42, 44};
    static constexpr std::uint8_t kReciprocal[] = {0, 0, 0, 20, 22, 30, 40, 43};
    static constexpr std::uint8_t kResult[] = {27, 28, 29, 25, 26, 5, 4, 3};
    u128* const r = ctx->gpr;
    const u128 scale = spu_ilhu(0x3a80); // 1/1024
    u128 window[8], value[8];
    for (unsigned k = 0; k < 8; ++k) {
        const unsigned at = 4096 - 128 + 16 * k;
        window[k] = spu_ls_read128(ctx, kMixerWindow + at);
        value[k] = spu_fm(spu_ls_read128(ctx, work._u32[0] + at), scale);
        r[kWindow[k]] = spu_pref_u32(window[k]._u32[3]);
        r[kResult[k]] = spu_ls_read128(ctx, output._u32[0] + at);
        if (!kValue[k]) continue;
        const u128 front = spu_pref_u32(value[k]._u32[3]);
        u128 reciprocal = spu_zero();
        reciprocal._f32[0] = m.tables.reciprocal[at / 4 + 3];
        r[kValue[k]] = front;
        r[kProduct[k]] = spu_fm(front, reciprocal);
        if (!kReciprocal[k]) continue;
        // The program moves the last value to the front. Zeros follow it.
        for (unsigned i = 1; i < 4; ++i) reciprocal._u32[i] = m.no_reciprocal;
        r[kReciprocal[k]] = reciprocal;
    }
    for (unsigned i = 8; i < 13; ++i) r[i] = r[i + 25];
    r[2] = spu_il(-1);
    r[6] = spu_pref_u32(r[3]._u32[3]);
    r[7] = spu_pref_u32(r[5]._u32[3]);
    r[23] = r[18];
    r[45] = spu_shlqbyi(value[7], 8);
    r[46] = spu_shlqbyi(window[7], 8);
    r[48] = spu_shlqbyi(window[4], 4);
    r[41] = spu_ai(output, 4096);
    r[47] = work;
    r[49] = spu_ila(kMixerWindow + 4096);
    const u128 stack = spu_ai(r[1], -64);
    r[50] = spu_cwd(stack, 12);
    r[51] = scale;
    r[52] = spu_cwd(stack, 8);
    r[53] = spu_cwd(stack, 4);
    r[54] = spu_cwd(stack, 0);
    r[55] = spu_il(4096);
}

// The return of a lifted function.
void leave(spu_context* ctx) { SPU_RET(ctx); }

// Both functions return nullptr, or the reason why the lifted code has to run.
const char* native_forward(spu_context* ctx, Mixer& m) {
    u128* const r = ctx->gpr;
    const u128 stack = r[1], input = r[3], output = r[4], work = r[5];
    const std::uint32_t frame = stack._u32[0], in = input._u32[0], out = output._u32[0], b = work._u32[0];
    // Register 6: -1 transforms without the window, another negative number with it, and a channel
    // number with it and with the test of the flag.
    const std::int32_t channel = r[6]._s32[0];
    std::uint32_t flag = 0;
    Areas areas;
    areas.add(in, 4096);
    areas.add(out, 4096);
    areas.add(b, 4096);
    areas.add(frame - 0x50, 0x70);
    if (channel >= 0) {
        flag = spu_ls_read32(ctx, kFlagPointer);
        if (flag & 3) return "flag address";
        areas.add(flag & ~15u, 16);
        areas.add(kChannelCount, 16);
    }
    if (!areas.good()) return "areas";

    MixerLastPair last;
    const auto result = mix_forward(m.tables, ctx->ls + in, ctx->ls + out, ctx->ls + b, channel != -1, last);
    if (result == MixerResult::refused) return "value range";
    m.kind = &g_forward;
    m.silent = result == MixerResult::silent;

    // The frame of the entry and, below it, the frame of the stages with their return address.
    spu_ls_write128(ctx, frame + 0x10, r[0]);
    spu_ls_write128(ctx, frame - 0x10, r[80]);
    spu_ls_write128(ctx, frame - 0x20, spu_link(0x6f5c));
    spu_ls_write128(ctx, frame - 0x30, stack);
    spu_ls_write128(ctx, frame - 0x50, spu_ai(stack, -48));
    spu_ls_write128(ctx, kPointerA, input);
    spu_ls_write128(ctx, kPointerB, work);
    // The last channel of a voice clears the flag.
    if (channel >= 0 && channel == ctx->ls[kChannelCount + 1] - 1) spu_ls_write32(ctx, flag, 0);

    leave_exchange(ctx, m, input, work, last);
    // The last pass of the loop that writes the output: 8 quadwords from 4 of each array.
    static constexpr std::uint8_t written[] = {6, 11, 4, 3, 5, 9, 7, 12};
    for (unsigned i = 0; i < 8; ++i) r[written[i]] = spu_ls_read128(ctx, out + 4096 - 128 + 16 * i);
    r[10] = spu_ls_read128(ctx, b + 2048 - 64);
    r[8] = spu_ls_read128(ctx, b + 2048 - 48);
    r[2] = spu_ls_read128(ctx, b + 2048 - 32);
    r[13] = spu_il(-1);
    r[14] = spu_ai(output, 4096);
    r[15] = r[20] = spu_il(2048);
    r[16] = m.constant[16];
    r[17] = m.constant[15];
    r[18] = work;
    r[19] = input;
    leave(ctx);
    return nullptr;
}

const char* native_inverse(spu_context* ctx, Mixer& m) {
    u128* const r = ctx->gpr;
    const u128 stack = r[1], output = r[4], work = r[5], overlap = r[6];
    const std::uint32_t frame = stack._u32[0], in = r[3]._u32[0], out = output._u32[0], b = work._u32[0];
    const bool divide = overlap._s32[0] == -1; // by the window, instead of the sum with the overlap buffer
    const std::uint32_t old = divide ? 0 : overlap._u32[0];
    Areas areas;
    areas.add(in, 4096);
    areas.add(out, divide ? 4096 : 2048);
    areas.add(b, 8192);
    areas.add(frame - 0x60, 0x80);
    if (!divide) areas.add(old, 2048);
    if (!areas.good()) return "areas";

    // The last pass of the sum leaves the old values of the buffer in registers.
    u128 before[4];
    if (!divide)
        for (unsigned i = 0; i < 4; ++i) before[i] = spu_ls_read128(ctx, old + 2048 - 64 + 16 * i);
    MixerLastPair last;
    const auto result = mix_inverse(m.tables, ctx->ls + in, ctx->ls + out, ctx->ls + b,
                                    divide ? nullptr : ctx->ls + old, last);
    if (result == MixerResult::refused) return "value range";
    m.kind = divide ? &g_inverse_window : &g_inverse;
    m.silent = result == MixerResult::silent;

    spu_ls_write128(ctx, frame + 0x10, r[0]);
    spu_ls_write128(ctx, frame - 0x10, r[80]);
    spu_ls_write128(ctx, frame - 0x20, r[81]);
    spu_ls_write128(ctx, frame - 0x30, spu_link(0x666c));
    spu_ls_write128(ctx, frame - 0x40, stack);
    spu_ls_write128(ctx, frame - 0x60, spu_ai(stack, -64));
    spu_ls_write128(ctx, kPointerA, work);
    spu_ls_write128(ctx, kPointerB, spu_ai(work, 4096));

    if (divide) {
        leave_division(ctx, m, output, work);
        leave(ctx);
        return nullptr;
    }
    // On the way back the program has exchanged its two arrays: a holds the imaginary parts.
    leave_exchange(ctx, m, spu_ai(work, 4096), work, last);
    // The last pass of the sum with the overlap buffer: 4 quadwords.
    r[2] = spu_ai(work, 2048 - 64);
    for (unsigned i = 0; i < 4; ++i) r[3 + i] = spu_ls_read128(ctx, b + 4096 - 64 + 16 * i);
    r[7] = before[2];
    r[8] = before[3];
    r[9] = before[0];
    r[10] = before[1];
    r[11] = spu_il(-1);
    r[12] = spu_ai(overlap, 2048);
    r[13] = spu_ai(output, 2048);
    r[14] = r[16] = spu_il(2048);
    r[15] = spu_ilhu(0x3a80);
    r[39] = r[40] = r[42] = spu_ilhu(0x8000);
    r[47] = work;
    leave(ctx);
    return nullptr;
}

struct Transform {
    const char* name;
    const char* (*native)(spu_context*, Mixer&);
    void (*original)(spu_context*);
};
constexpr Transform kForward{"forward", native_forward, game_original_mixer_forward};
constexpr Transform kInverse{"inverse", native_inverse, game_original_mixer_inverse};

[[noreturn]] void difference(const Transform& t, const char* what, unsigned place, const void* original,
                             const void* native, unsigned size) {
    std::fprintf(stderr, "NATIVE_MIXER_ERROR %s at call %llu: %s %X differs, original", t.name, g_calls.get(),
                 what, place);
    for (unsigned i = 0; i < size; ++i) std::fprintf(stderr, " %02x", static_cast<const std::uint8_t*>(original)[i]);
    std::fprintf(stderr, ", native");
    for (unsigned i = 0; i < size; ++i) std::fprintf(stderr, " %02x", static_cast<const std::uint8_t*>(native)[i]);
    std::fprintf(stderr, "\n");
    std::abort();
}

// Runs the native form on the context and the lifted code on a copy of it, and compares them: the
// registers, the local store and pc. The other fields of a context are the channels and the state of
// the runtime, and another thread may write to some of them at any time. The native form touches
// none of them. The comparison with the state before the call shows that the lifted code also does not.
const char* compare_forms(spu_context* ctx, Mixer& m, const Transform& t) {
    if (!m.original) {
        m.original = std::make_unique<spu_context>();
        m.before = std::make_unique<spu_context>();
    }
    spu_context *const original = m.original.get(), *const before = m.before.get();
    std::memcpy(original, ctx, sizeof *ctx);
    original->ls = original->ls_store;
    const std::size_t rest = sizeof *ctx - offsetof(spu_context, ls);
    std::memcpy(&before->ls, &original->ls, rest);
    if (const char* const reason = t.native(ctx, m)) return reason;

    // The bracket that lifted code puts around a call. It runs the jumps until the return.
    void (*const jump)(spu_context*) = g_spu_trampoline_fn;
    g_spu_trampoline_fn = nullptr;
    ++original->host_depth;
    t.original(original);
    spu_drain_call(original, ctx->gpr[0]._u32[0]);
    --original->host_depth;
    g_spu_trampoline_fn = jump;

    if (std::memcmp(original->gpr, ctx->gpr, sizeof ctx->gpr))
        for (unsigned i = 0; i < 128; ++i)
            if (std::memcmp(original->gpr + i, ctx->gpr + i, 16))
                difference(t, "register", i, original->gpr + i, ctx->gpr + i, 16);
    if (std::memcmp(original->ls_store, ctx->ls_store, SPU_LS_SIZE))
        for (unsigned at = 0; at < SPU_LS_SIZE; at += 16)
            if (std::memcmp(original->ls_store + at, ctx->ls_store + at, 16))
                difference(t, "local store", at, original->ls_store + at, ctx->ls_store + at, 16);
    if (original->pc != ctx->pc) difference(t, "pc", 0, &original->pc, &ctx->pc, 4);
    // pc and the notes of the runtime about its jumps.
    original->pc = before->pc;
    original->steps = before->steps;
    original->drain_ret_pc = before->drain_ret_pc;
    const auto *x = reinterpret_cast<const std::uint8_t*>(&original->ls), *y = reinterpret_cast<const std::uint8_t*>(&before->ls);
    for (std::size_t at = 0; at < rest; ++at)
        if (x[at] != y[at]) difference(t, "field of the context at", unsigned(offsetof(spu_context, ls) + at), x + at, y + at, 1);
    g_compared.add();
    return nullptr;
}

void run(spu_context* ctx, const Transform& t) {
    const Policy& control = policy();
    if (control.mode == Mode::original) {
        t.original(ctx);
        return;
    }
    g_calls.add();
    const char* reason = control.cpu ? check_state(ctx) : "processor without AVX2 and FMA";
    if (!reason) {
        Mixer& m = mixer();
        reason = check_program(ctx, m);
        if (!reason) reason = control.mode == Mode::shadow ? compare_forms(ctx, m, t) : t.native(ctx, m);
        if (!reason) {
            m.kind->add();
            if (m.silent) g_silent.add();
        }
    }
    if (reason) {
        report_original(reason);
        t.original(ctx);
    }
    report();
}

void enter(spu_context* ctx, const Transform& t) {
    try {
        run(ctx, t);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "NATIVE_MIXER_ERROR %s\n", error.what());
        std::abort();
    }
}
} // namespace

extern "C" void motorstorm_mixer_forward(spu_context* ctx) { enter(ctx, kForward); }
extern "C" void motorstorm_mixer_inverse(spu_context* ctx) { enter(ctx, kInverse); }

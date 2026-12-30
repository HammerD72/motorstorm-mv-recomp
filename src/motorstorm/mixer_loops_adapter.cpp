// The small loops of the sound mixer and the two loops of its race filter (MS_NATIVE_MIXER_LOOPS).
//
// The mixer is an SPU program. Much of its time goes into loops that multiply, add, copy or clear
// 4 KB of samples. With MS_NATIVE_MIXER_LOOPS=1 such a loop runs natively (mixer_loops.cpp) up to
// its last pass, and the lifted loop does the last pass. So each register ends as the game leaves
// it, and the lines after the loop stay lifted. A native part that has to stop early leaves the
// registers as the lifted loop has them before that pass, and the lifted loop goes on there.
// MS_NATIVE_MIXER_LOOPS=shadow runs both forms on copies, compares them and stops the program at a
// difference; the game gets the lifted result. Unset or 0: only the lifted loops run.
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "mixer_loops.h"
#include "native_cpu.h"
#include "spu_context.h"
#include "spu_lockstep.h"

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace motorstorm::game;

namespace {
enum Kind : std::uint8_t { gain_add, gain, copy, fill };
}

// The loops of the mixer by their address in the program. The columns are numbers of registers:
// the address of the input, the address of the output, a second part of the output address, the
// gains or the bytes to fill with, the counter, and the value that ends the loop. 0: none.
// A counter that is also an address goes up by 128 in a pass, another one by 8. A loop without an
// end register ends at 256. scripts/native_game_binding.py has the same loops with their hashes.
//       address  kind    input output base value counter end
#define MIXER_LOOPS(LOOP) \
    LOOP(b3c8, gain_add, 20, 18, 0, 19, 21, 0) \
    LOOP(b230, gain_add, 20, 18, 0, 19, 21, 0) \
    LOOP(b6a8, gain_add, 19, 18, 0, 20, 21, 0) \
    LOOP(b9e0, gain_add, 19, 18, 0, 20, 21, 0) \
    LOOP(bd18, gain_add, 19, 18, 0, 20, 21, 0) \
    LOOP(cbd0, gain_add, 19, 18, 0, 21, 20, 0) \
    LOOP(cf18, gain_add, 20, 18, 0, 19, 22, 0) \
    LOOP(afb0, gain, 12, 11, 0, 19, 13, 0) \
    LOOP(cb28, gain, 12, 11, 0, 19, 13, 0) \
    LOOP(aee8, copy, 10, 11, 0, 0, 10, 12) \
    LOOP(c8a8, copy, 10, 11, 0, 0, 10, 80) \
    LOOP(c93c, copy, 11, 10, 0, 0, 10, 12) \
    LOOP(c9d0, copy, 10, 11, 0, 0, 10, 80) \
    LOOP(ca6c, copy, 11, 10, 0, 0, 10, 12) \
    LOOP(40e0, copy, 10, 11, 0, 0, 10, 12) \
    LOOP(425c, copy, 10, 11, 0, 0, 10, 12) \
    LOOP(7e48, fill, 0, 6, 7, 5, 6, 8) \
    LOOP(b918, fill, 0, 3, 0, 4, 5, 6) \
    LOOP(bc58, fill, 0, 4, 0, 5, 6, 7)

// The lifted functions. The binding renames the bodies and lets the game call motorstorm_...
extern "C" {
#define LOOP(address, ...) \
    void game_original_mixer_##address(spu_context*); \
    void motorstorm_mixer_##address(spu_context*);
MIXER_LOOPS(LOOP)
#undef LOOP
void game_original_mixer_4400(spu_context*);
void motorstorm_mixer_4400(spu_context*);
void spu_0000_at_00EDE500_spu_func_00004450(spu_context*);
#if MOTORSTORM_RACE_FILTER
void game_original_race_filter_2f210(spu_context*);
void motorstorm_race_filter_2f210(spu_context*);
void game_original_race_filter_2f4f0(spu_context*);
void motorstorm_race_filter_2f4f0(spu_context*);
#endif
}

namespace {
struct Loop {
    void (*original)(spu_context*);
    Kind kind;
    std::uint8_t input, output, base, value, counter, end;
};
enum Which : unsigned {
#define LOOP(address, ...) loop_##address,
    MIXER_LOOPS(LOOP)
#undef LOOP
    envelope, first_filter, second_filter, all_loops
};
const char* const names[all_loops] = {
#define LOOP(address, ...) #address,
    MIXER_LOOPS(LOOP)
#undef LOOP
    "4400", "2f210", "2f4f0"
};
const Loop loops[] = {
#define LOOP(address, ...) {game_original_mixer_##address, __VA_ARGS__},
    MIXER_LOOPS(LOOP)
#undef LOOP
};

enum class Mode { lifted, shadow, native };

[[noreturn]] void give_up(const char* text) {
    std::fprintf(stderr, "NATIVE_MIXER_ERROR %s\n", text);
    std::abort();
}

struct Policy {
    Mode mode = Mode::lifted;
    Policy() {
        const char* const text = std::getenv("MS_NATIVE_MIXER_LOOPS");
        if (!text || !std::strcmp(text, "0")) {}
        else if (!std::strcmp(text, "shadow")) mode = Mode::shadow;
        else if (!std::strcmp(text, "1")) mode = Mode::native;
        else give_up("MS_NATIVE_MIXER_LOOPS must be 0, shadow or 1");
        const bool cpu = supports_native_world_transforms();
        if (mode != Mode::lifted || !cpu)
            std::fprintf(stderr, "[native-mixer] mode=%s cpu=%d\n", text ? text : "0", int(cpu));
        if (!cpu) mode = Mode::lifted; // needs AVX2 and FMA
    }
};
Mode selected_mode() {
    static const Policy policy;
    return policy.mode;
}

// Counters for the log. One mixer runs at a time, so a plain load and store is enough.
struct Counts {
    std::atomic<std::uint64_t> calls[all_loops], passes, stopped, refused, compared;
};
Counts counts;
void add(std::atomic<std::uint64_t>& counter, std::uint64_t amount) {
    counter.store(counter.load(std::memory_order_relaxed) + amount, std::memory_order_relaxed);
}
unsigned long long get(const std::atomic<std::uint64_t>& counter) {
    return counter.load(std::memory_order_relaxed);
}

void write_log(unsigned long long calls) {
    char text[1024];
    int at = std::snprintf(text, sizeof text,
        "[native-mixer] calls=%llu passes=%llu stopped=%llu refused=%llu compared=%llu |", calls,
        get(counts.passes), get(counts.stopped), get(counts.refused), get(counts.compared));
    for (unsigned which = 0; which < all_loops && at > 0 && at < int(sizeof text); ++which)
        if (const auto n = get(counts.calls[which]))
            at += std::snprintf(text + at, sizeof text - at, " %s=%llu", names[which], n);
    std::fprintf(stderr, "%s\n", text);
}
// A line after 16384 calls, about half a second, and one after each million.
void count_call(Which which) {
    static std::atomic<std::uint64_t> all{0};
    add(counts.calls[which], 1);
    add(all, 1);
    const auto calls = get(all);
    if (calls == 1u << 14 || !(calls & ((1u << 20) - 1))) write_log(calls);
}

// The lifted loop does the whole work: the registers or the state have a form that the native code
// does not cover. The game does not need this; the log shows the first one.
void refuse(Which which, const char* reason) {
    if (!get(counts.refused))
        std::fprintf(stderr, "[native-mixer] first refusal: loop=%s reason=%s\n", names[which], reason);
    add(counts.refused, 1);
}

std::uint32_t word(const spu_context* ctx, unsigned reg) { return ctx->gpr[reg]._u32[0]; }
void add_to(spu_context* ctx, unsigned reg, std::uint32_t amount) {
    for (auto& lane : ctx->gpr[reg]._u32) lane += amount;
}
void set_all(spu_context* ctx, unsigned reg, std::uint32_t value) {
    for (auto& lane : ctx->gpr[reg]._u32) lane = value;
}

// The probes of the local store want to see each access of the lifted code.
const char* watched(const spu_context* ctx) {
    if (ctx->ls != ctx->ls_store) return "local store";
    if (g_spu_ls_gate > 0) return "probe";
    return nullptr;
}
// The lifted code uses the lower 18 bits of an address without the last four.
const char* outside(std::uint32_t address, std::uint32_t bytes) {
    if (address & 15) return "alignment";
    if (address > SPU_LS_SIZE - bytes) return "range";
    // A store to this address of the policy program (image 200) has a side effect.
    if (address <= 0x12f0 && 0x12f0 < address + bytes) return "policy";
    return nullptr;
}
bool overlap(std::uint32_t a, std::uint32_t a_bytes, std::uint32_t b, std::uint32_t b_bytes) {
    return a < b + b_bytes && b < a + a_bytes;
}

// ---- The loops of the mixer -------------------------------------------------------------------

struct Work {
    std::uint32_t input, output, passes; // addresses in the local store and the passes left
};
const char* examine(const spu_context* ctx, const Loop& loop, Work& work) {
    if (const char* reason = watched(ctx)) return reason;
    const std::uint32_t step = loop.counter == loop.input || loop.counter == loop.output ? mixer_pass_bytes : 8;
    const std::uint32_t left = (loop.end ? word(ctx, loop.end) : 256) - word(ctx, loop.counter);
    if (!left || left % step || left / step > SPU_LS_SIZE / mixer_pass_bytes) return "counter";
    work.passes = left / step;
    const std::uint32_t bytes = work.passes * mixer_pass_bytes;
    work.output = word(ctx, loop.output) + (loop.base ? word(ctx, loop.base) : 0);
    work.input = loop.input ? word(ctx, loop.input) : work.output;
    if (const char* reason = outside(work.output, bytes)) return reason;
    return outside(work.input, bytes);
}

// All passes but the last one.
void run_native(spu_context* ctx, const Loop& loop, const Work& work) {
    const std::uint32_t most = work.passes - 1;
    std::uint8_t* const to = ctx->ls + work.output;
    const std::uint8_t* const from = ctx->ls + work.input;
    std::uint32_t done = most;
    switch (loop.kind) {
    case gain_add: done = mix_gain_add(to, from, ctx->gpr[loop.value]._f32, most); break;
    case gain: done = mix_gain(to, from, ctx->gpr[loop.value]._f32, most); break;
    case copy: mix_copy(to, from, most); break;
    case fill: {
        std::uint8_t bytes[16];
        spu_ls_store16(bytes, ctx->gpr[loop.value]);
        mix_fill(to, bytes, most);
        break;
    }
    }
    if (loop.input) add_to(ctx, loop.input, done * mixer_pass_bytes);
    add_to(ctx, loop.output, done * mixer_pass_bytes);
    if (loop.counter != loop.input && loop.counter != loop.output) add_to(ctx, loop.counter, done * 8);
    add(counts.passes, done);
    if (done < most) add(counts.stopped, 1);
}

// ---- The volume of a voice, 0x4400 --------------------------------------------------------------

// The function multiplies the samples at r3: eight gains for each channel. It has three loops, one
// in the other, and the innermost body begins at 0x4450. The native part ends before a pass of
// that body and sets the registers as the lifted code has them there.
constexpr std::uint32_t channel_count = 0x2EBA0; // the quadword; the count is its second byte
constexpr std::uint32_t gain_table = 0x3CD00;
constexpr std::uint32_t gain_table_bytes = envelope_gains * 4;
constexpr std::uint32_t channel_passes = envelope_gains * envelope_gain_passes;

const char* examine_envelope(const spu_context* ctx, Work& work) {
    if (const char* reason = watched(ctx)) return reason;
    // The lifted function tests for these between its parts.
    if (ctx->int_enable) return "interrupts";
    if (yz_lockstep_enabled()) return "lockstep";
    work.passes = ctx->ls[channel_count + 1] * channel_passes;
    work.input = work.output = word(ctx, 3);
    if (!work.passes) return nullptr;
    const std::uint32_t bytes = work.passes * mixer_pass_bytes;
    if (bytes > SPU_LS_SIZE) return "range";
    if (const char* reason = outside(work.output, bytes)) return reason;
    if (overlap(work.output, bytes, channel_count, 16) || overlap(work.output, bytes, gain_table, gain_table_bytes))
        return "overlap";
    return nullptr;
}

void run_native_envelope(spu_context* ctx, const Work& work) {
    const std::uint32_t most = work.passes - 1;
    const std::uint32_t done = mix_envelope(ctx->ls + work.output, ctx->ls + gain_table, most);
    const std::uint32_t channel = done / channel_passes;
    const std::uint32_t which = done / envelope_gain_passes % envelope_gains;
    const std::uint32_t pass = done % envelope_gain_passes;
    ctx->gpr[21] = ctx->gpr[3];
    ctx->gpr[14] = ctx->gpr[3];
    add_to(ctx, 14, (channel * channel_passes + which * envelope_gain_passes) * mixer_pass_bytes);
    ctx->gpr[11] = ctx->gpr[14];
    add_to(ctx, 11, pass * mixer_pass_bytes);
    set_all(ctx, 12, spu_ls_read32(ctx, gain_table + 4 * which));
    set_all(ctx, 13, pass * 8);
    set_all(ctx, 15, gain_table + 4 * which);
    set_all(ctx, 16, 0x10203);
    set_all(ctx, 17, envelope_gain_passes * mixer_pass_bytes);
    set_all(ctx, 18, gain_table + gain_table_bytes);
    set_all(ctx, 19, channel * channel_passes * mixer_pass_bytes);
    set_all(ctx, 20, channel);
    set_all(ctx, 22, channel_passes * mixer_pass_bytes);
    ctx->pc = 0x4450;
    g_spu_trampoline_fn = spu_0000_at_00EDE500_spu_func_00004450;
    add(counts.passes, done);
    if (done < most) add(counts.stopped, 1);
}

// ---- The comparison -----------------------------------------------------------------------------

struct Copies {
    spu_context lifted, native;
};
Copies& thread_copies() {
    struct Owner {
        Copies* copies = static_cast<Copies*>(std::calloc(1, sizeof(Copies)));
        ~Owner() { std::free(copies); }
    };
    thread_local Owner owner;
    if (!owner.copies) give_up("no memory for the copies");
    return *owner.copies;
}
struct Range {
    std::uint32_t address, bytes;
};
constexpr std::size_t store_begin = offsetof(spu_context, ls_store);
constexpr std::size_t store_end = offsetof(spu_context, ls);

[[noreturn]] void report(Which which, const spu_context& lifted, const spu_context& native) {
    std::fprintf(stderr, "NATIVE_MIXER_DIFFERENCE loop=%s comparison=%llu\n", names[which], get(counts.compared) + 1);
    for (unsigned reg = 0; reg < 128; ++reg)
        for (unsigned lane = 0; lane < 4; ++lane)
            if (lifted.gpr[reg]._u32[lane] != native.gpr[reg]._u32[lane])
                std::fprintf(stderr, "  r%u word %u: lifted %08x native %08x\n", reg, lane,
                             lifted.gpr[reg]._u32[lane], native.gpr[reg]._u32[lane]);
    unsigned shown = 0;
    for (std::uint32_t at = 0; at < SPU_LS_SIZE && shown < 16; at += 4)
        if (std::memcmp(lifted.ls_store + at, native.ls_store + at, 4)) {
            std::fprintf(stderr, "  memory %05x: lifted %08x native %08x\n", at,
                         spu_ls_read32(&lifted, at), spu_ls_read32(&native, at));
            ++shown;
        }
    give_up("the native loop and the lifted loop differ");
}

// Runs the lifted function on one copy and the native form on the other. Both get all registers and
// the memory that the loop uses. The first comparison of a loop and each 64th take the whole
// context, so a store to a wrong place shows too. The state of the game does not change.
template <class Lifted, class Native>
void compare(Which which, const spu_context* ctx, const Range* ranges, unsigned range_count,
             Lifted run_lifted, Native run_native_form) {
    Copies& copies = thread_copies();
    spu_context &lifted = copies.lifted, &native = copies.native;
    const bool whole = get(counts.calls[which]) % 64 == 1;
    const auto take = [&](spu_context& to, const spu_context& from) {
        auto* const target = reinterpret_cast<char*>(&to);
        const auto* const source = reinterpret_cast<const char*>(&from);
        std::memcpy(target, source, store_begin);
        std::memcpy(target + store_end, source + store_end, sizeof(spu_context) - store_end);
        to.ls = to.ls_store;
        if (whole) std::memcpy(to.ls_store, from.ls, SPU_LS_SIZE);
        else for (unsigned i = 0; i < range_count; ++i)
            std::memcpy(to.ls_store + ranges[i].address, from.ls + ranges[i].address, ranges[i].bytes);
    };
    // Another thread can write to the mailboxes of the game's context. So the second copy is one of the first.
    take(lifted, *ctx);
    take(native, lifted);
    const auto queued = g_spu_trampoline_fn;
    const auto run = [queued](spu_context& on, auto form) {
        g_spu_trampoline_fn = nullptr;
        form(&on);
        const auto next = g_spu_trampoline_fn;
        g_spu_trampoline_fn = queued;
        return next;
    };
    const auto lifted_next = run(lifted, run_lifted);
    const auto native_next = run(native, run_native_form);
    native.ls = lifted.ls;
    bool same = lifted_next == native_next && !std::memcmp(&lifted, &native, store_begin) &&
        !std::memcmp(reinterpret_cast<const char*>(&lifted) + store_end,
                     reinterpret_cast<const char*>(&native) + store_end, sizeof(spu_context) - store_end);
    if (whole) same = same && !std::memcmp(lifted.ls_store, native.ls_store, SPU_LS_SIZE);
    else for (unsigned i = 0; i < range_count; ++i)
        same = same && !std::memcmp(lifted.ls_store + ranges[i].address, native.ls_store + ranges[i].address, ranges[i].bytes);
    if (!same) {
        native.ls = native.ls_store;
        report(which, lifted, native);
    }
    add(counts.compared, 1);
}

void run_loop(spu_context* ctx, Which which) {
    const Loop& loop = loops[which];
    const Mode mode = selected_mode();
    if (mode != Mode::lifted) {
        count_call(which);
        Work work;
        if (const char* const reason = examine(ctx, loop, work)) refuse(which, reason);
        else if (mode == Mode::native) run_native(ctx, loop, work);
        else {
            const std::uint32_t bytes = work.passes * mixer_pass_bytes;
            const Range ranges[] = {{work.input, bytes}, {work.output, bytes}};
            compare(which, ctx, ranges, 2, loop.original, [&](spu_context* on) {
                run_native(on, loop, work);
                loop.original(on);
            });
        }
    }
    loop.original(ctx);
}

void run_envelope(spu_context* ctx) {
    const Mode mode = selected_mode();
    if (mode != Mode::lifted) {
        count_call(envelope);
        Work work;
        if (const char* const reason = examine_envelope(ctx, work)) refuse(envelope, reason);
        else if (!work.passes) {}
        else if (mode == Mode::native) {
            run_native_envelope(ctx, work);
            return; // the lifted code goes on at 0x4450
        } else {
            // On a copy the parts of the function follow each other here, up to its return.
            const auto finish = [](spu_context* on) {
                while (const auto next = g_spu_trampoline_fn) {
                    if (next == spu_indirect_branch) break;
                    g_spu_trampoline_fn = nullptr;
                    next(on);
                }
            };
            const Range ranges[] = {{work.output, work.passes * mixer_pass_bytes},
                                    {channel_count, 16}, {gain_table, gain_table_bytes}};
            compare(envelope, ctx, ranges, 3,
                    [&](spu_context* on) { game_original_mixer_4400(on); finish(on); },
                    [&](spu_context* on) { run_native_envelope(on, work); finish(on); });
        }
    }
    game_original_mixer_4400(ctx);
}

// ---- The race filter ----------------------------------------------------------------------------

#if MOTORSTORM_RACE_FILTER
// One channel goes through two loops of 512 samples. The lifted loops work with one sample in the
// first word of a register. The other three words repeat the sums with wrong factors and grow to
// the largest number; nothing reads them. The native part leaves zeros there in r27 and r39 (r28
// and r40 in the second loop). All other words are the same.
struct FilterLoop {
    Which which;
    void (*original)(spu_context*);
    std::uint8_t counter, y1, y2;
    std::uint32_t offset;                        // from the addresses in r17 and r16 to the samples
    struct { std::uint8_t reg; std::uint16_t value; } fixed[7]; // offsets and, last, the end of the counter
};
const FilterLoop filters[] = {
    {first_filter, game_original_race_filter_2f210, 42, 27, 39, 0,
     {{38, 4}, {37, 8}, {36, 12}, {34, 20}, {41, 24}, {40, 28}, {43, 512}}},
    {second_filter, game_original_race_filter_2f4f0, 41, 28, 40, 0x800,
     {{39, 0x804}, {38, 0x808}, {37, 0x80c}, {36, 0x814}, {26, 0x818}, {25, 0x81c}, {44, 1024}}},
};

// Three effects share the address of the filter, and the mixer loads one over the other. The
// FNV-1a-64 number of the loaded bytes names it, as in the runtime (docs/research/SPU_INVENTORY.md,
// id 24). It is computed only when the bytes are not those of the last call.
constexpr std::uint32_t filter_code = 0x2F000, filter_code_bytes = 0x740;
constexpr std::uint64_t filter_fingerprint = 0x8B06A1CF24001C90;
bool filter_is_loaded(const spu_context* ctx) {
    thread_local std::uint8_t last[filter_code_bytes];
    thread_local bool known = false, loaded = false;
    const std::uint8_t* const code = ctx->ls + filter_code;
    if (!known || std::memcmp(last, code, filter_code_bytes)) {
        std::memcpy(last, code, filter_code_bytes);
        std::uint64_t number = 1469598103934665603;
        for (const std::uint8_t byte : last) number = (number ^ byte) * 1099511628211;
        known = true;
        loaded = number == filter_fingerprint;
    }
    return loaded;
}

const char* examine_filter(const spu_context* ctx, const FilterLoop& loop, Work& work) {
    if (const char* reason = watched(ctx)) return reason;
    if (!filter_is_loaded(ctx)) return "another effect";
    for (const auto& fixed : loop.fixed)
        if (word(ctx, fixed.reg) != fixed.value) return "registers";
    const std::uint32_t left = loop.fixed[6].value - word(ctx, loop.counter);
    if (!left || left % 8 || left / 8 > filter_most_passes) return "counter";
    work.passes = left / 8;
    work.input = word(ctx, 17) + loop.offset;
    work.output = word(ctx, 16) + loop.offset;
    const std::uint32_t bytes = work.passes * filter_pass_bytes;
    if (const char* reason = outside(work.output, bytes)) return reason;
    if (const char* reason = outside(work.input, bytes)) return reason;
    return overlap(work.input, bytes, work.output, bytes) ? "overlap" : nullptr;
}
FilterState filter_state(const spu_context* ctx, const FilterLoop& loop) {
    const auto first = [ctx](unsigned reg) { return ctx->gpr[reg]._f32[0]; };
    return {first(22), first(20), first(19), first(18), first(21),
            first(24), first(31), first(loop.y1), first(loop.y2)};
}
// The lifted loop turns the quadword of the last two inputs so that each of them is in the first word.
void set_last_inputs(spu_context* ctx, std::uint32_t input_end) {
    const u128 last = spu_ls_load16(ctx->ls + input_end - 16);
    for (unsigned lane = 0; lane < 4; ++lane) {
        ctx->gpr[24]._u32[lane] = last._u32[(lane + 3) & 3];
        ctx->gpr[31]._u32[lane] = last._u32[(lane + 2) & 3];
    }
}
void set_first(spu_context* ctx, unsigned reg, float value) {
    ctx->gpr[reg] = u128{};
    ctx->gpr[reg]._f32[0] = value;
}

void run_native_filter(spu_context* ctx, const FilterLoop& loop, const Work& work) {
    const std::uint32_t most = work.passes - 1;
    FilterState state = filter_state(ctx, loop);
    const std::uint32_t done = mix_filter(ctx->ls + work.output, ctx->ls + work.input, state, most);
    if (done) {
        set_last_inputs(ctx, work.input + done * filter_pass_bytes);
        set_first(ctx, loop.y1, state.y1);
        set_first(ctx, loop.y2, state.y2);
        add_to(ctx, 17, done * filter_pass_bytes);
        add_to(ctx, 16, done * filter_pass_bytes);
        add_to(ctx, loop.counter, done * 8);
    }
    add(counts.passes, done);
    if (done < most) add(counts.stopped, 1);
}

// The lines after the lifted loop store the state and start a transfer to main memory. They must
// run once. So the native form writes to a buffer here, all passes, and the lifted function runs on
// the game's context. After both lines r28 and r40 hold the last two outputs.
void compare_filter(spu_context* ctx, const FilterLoop& loop, const Work& work) {
    alignas(32) std::uint8_t output[filter_most_passes * filter_pass_bytes];
    FilterState state = filter_state(ctx, loop);
    const std::uint32_t done = mix_filter(output, ctx->ls + work.input, state, work.passes);
    loop.original(ctx);
    const std::uint32_t bytes = done * filter_pass_bytes;
    std::uint32_t at = 0;
    while (at < bytes && !std::memcmp(output + at, ctx->ls + work.output + at, 4)) at += 4;
    const auto bits = [](float value) { std::uint32_t number; std::memcpy(&number, &value, 4); return number; };
    const bool same_end = done < work.passes ||
        (bits(state.y1) == word(ctx, 28) && bits(state.y2) == word(ctx, 40) &&
         bits(state.x1) == word(ctx, 24) && bits(state.x2) == word(ctx, 31));
    if (at < bytes || !same_end) {
        std::fprintf(stderr, "NATIVE_MIXER_DIFFERENCE loop=%s comparison=%llu\n", names[loop.which], get(counts.compared) + 1);
        if (at < bytes)
            std::fprintf(stderr, "  sample %u: lifted %02x%02x%02x%02x native %02x%02x%02x%02x\n", at / 4,
                         ctx->ls[work.output + at], ctx->ls[work.output + at + 1],
                         ctx->ls[work.output + at + 2], ctx->ls[work.output + at + 3],
                         output[at], output[at + 1], output[at + 2], output[at + 3]);
        std::fprintf(stderr, "  last two outputs: lifted %08x %08x native %08x %08x\n", word(ctx, 28), word(ctx, 40),
                     bits(state.y1), bits(state.y2));
        std::fprintf(stderr, "  last two inputs: lifted %08x %08x native %08x %08x\n", word(ctx, 24), word(ctx, 31),
                     bits(state.x1), bits(state.x2));
        give_up("the native loop and the lifted loop differ");
    }
    add(counts.compared, 1);
}

void run_filter(spu_context* ctx, const FilterLoop& loop) {
    const Mode mode = selected_mode();
    if (mode != Mode::lifted) {
        count_call(loop.which);
        Work work;
        if (const char* const reason = examine_filter(ctx, loop, work)) refuse(loop.which, reason);
        else if (mode == Mode::native) run_native_filter(ctx, loop, work);
        else {
            compare_filter(ctx, loop, work);
            return;
        }
    }
    loop.original(ctx);
}
#endif
} // namespace

#define LOOP(address, ...) \
    extern "C" void motorstorm_mixer_##address(spu_context* ctx) { run_loop(ctx, loop_##address); }
MIXER_LOOPS(LOOP)
#undef LOOP
extern "C" void motorstorm_mixer_4400(spu_context* ctx) { run_envelope(ctx); }
#if MOTORSTORM_RACE_FILTER
extern "C" void motorstorm_race_filter_2f210(spu_context* ctx) { run_filter(ctx, filters[0]); }
extern "C" void motorstorm_race_filter_2f4f0(spu_context* ctx) { run_filter(ctx, filters[1]); }
#endif

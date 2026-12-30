// The adapter of the native resampler (src/motorstorm/pcm_cubic_adapter.cpp) on random SPU contexts.
//
// The routine of the game is written out below in whole-number arithmetic. It takes the place of the lifted
// code, and it is the reference of this test. One pass makes 16 samples; a call makes passes until the counter
// in r74 is 64, restores the registers of its caller and returns. The same context goes through the routine and
// through the adapter. The registers, every byte of the local store and the rest of the context must agree.
// The native form leaves the scratch registers r2 to r15 and r19 to r61 as they were, and nothing else.
// No code and no data of the game is here: the tables that the adapter compares hold random bytes.
//
// Modes: native, refused, reference, shadow, once, and "lie N": shadow with a routine that leaves one wrong value.
#include "spu_context.h"
#include "spu_float.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <immintrin.h>
#include <memory>
#include <string>

extern "C" {
void motorstorm_pcm_cubic(spu_context*);
SPU_THREAD_LOCAL void (*g_spu_trampoline_fn)(spu_context*);
int g_spu_ls_watch_n;
std::uint8_t* vm_base;
}

namespace {
using u32 = std::uint32_t;
constexpr u32 sign = 0x80000000u, half = 0x3f000000u, entry = 0x9d5c, return_address = 0xa5e0;
constexpr int image = 7;
int passes, lie = -1, observed, lockstep, code_matches = 1, failures;

struct Random {
    std::uint64_t state = 0x9e3779b97f4a7c15u;
    std::uint64_t next() { state ^= state << 13; state ^= state >> 7; state ^= state << 17; return state; }
    u32 below(u32 n) { return u32((next() >> 20) % n); }
} rng;

// The whole part of a position, towards zero. A number below 2^-126 is 0.
std::int32_t whole(u32 bits) {
    const u32 exponent = bits >> 23 & 255, digits = (bits & 0x7fffffu) | 0x800000u;
    const u32 size = exponent < 127 ? 0 : exponent <= 150 ? digits >> (150 - exponent) : 0x7fffffffu;
    return bits & sign ? -std::int32_t(size) : std::int32_t(size);
}
u32 real(std::int32_t n, int exponent) { return spu_sf_pack(std::uint64_t(n < 0 ? -std::int64_t(n) : n), exponent, n < 0 ? sign : 0); }
u32 minus(u32 a, u32 b) { return spu_sf_add(a, b ^ sign); }

void pass(spu_context* ctx) {
    u32 position[16], output[16], tangent[16], point[16];
    for (u32 i = 0; i < 16; ++i) position[i] = ctx->gpr[73 - i / 4]._u32[i % 4];
    for (u32 i = 0; i < 16; ++i) {
        const std::int32_t index = whole(position[i]);
        const u32 t = minus(position[i], real(index, 0));
        u32 x[4];
        for (u32 k = 0; k < 4; ++k) {
            const u32 at = ctx->gpr[80]._u32[0] + 2 * (u32(index) + k);
            x[k] = real(std::int16_t(ctx->ls[at & SPU_LS_MASK] << 8 | ctx->ls[(at + 1) & SPU_LS_MASK]), -15);
        }
        tangent[i] = spu_sf_mul(minus(x[2], x[0]), half);
        const u32 difference = minus(x[1], x[2]), first = spu_sf_add(tangent[i], difference);
        const u32 cubic = spu_sf_madd(minus(x[3], x[1]), half, spu_sf_add(difference, first), 0);
        const u32 inner = spu_sf_madd(t, cubic, spu_sf_add(first, cubic) ^ sign, 0);
        point[i] = x[1];
        output[i] = spu_sf_madd(t, spu_sf_madd(t, inner, tangent[i], 0), x[1], 0);
    }
    for (u32 group = 0; group < 4; ++group)
        for (u32 lane = 0; lane < 4; ++lane)
            ctx->gpr[73 - group]._u32[lane] = spu_sf_add(ctx->gpr[group ? 74 - group : 70]._u32[lane], ctx->gpr[65]._u32[lane]);
    spu_ls_write128(ctx, ctx->gpr[1]._u32[0] + 32, ctx->gpr[73]);
    for (u32 group = 0; group < 4; ++group) {
        u128 value;
        std::memcpy(static_cast<void*>(&value), output + group * 4, 16);
        spu_ls_write128(ctx, ctx->gpr[69]._u32[0] + group * 16, value);
    }
    // r2 to r61 are the scratch of a pass. Three of them have a known meaning: the tangents of the last eight
    // samples and the points of the last four. The others get any value that depends on the pass.
    for (u32 r = 2; r < 62; ++r)
        for (u32 lane = 0; lane < 4; ++lane)
            ctx->gpr[r]._u32[lane] = r == 16 ? tangent[8 + lane] : r == 17 ? tangent[12 + lane] : r == 18 ? point[12 + lane] :
                position[(r + lane) % 16] * (2 * r + 1) ^ output[(r * 5 + lane) % 16];
    for (u32 lane = 0; lane < 4; ++lane) {
        ctx->gpr[69]._u32[lane] += 64;
        ctx->gpr[62]._u32[lane] = ++ctx->gpr[74]._u32[lane] == 64 ? ~0u : 0u;
    }
}

void routine(spu_context* ctx) {
    do { pass(ctx); ++passes; } while (!ctx->gpr[62]._u32[0]);
    for (u32& word : ctx->gpr[1]._u32) word += 336;
    const u32 stack = ctx->gpr[1]._u32[0];
    for (u32 r = 0; r < 4; ++r) ctx->gpr[80 + r] = spu_ls_read128(ctx, stack - 16 * (r + 1));
    ctx->gpr[0] = spu_ls_read128(ctx, stack + 16);
    ctx->pc = ctx->gpr[0]._u32[0];
    if (!ctx->host_depth) g_spu_trampoline_fn = spu_indirect_branch;
}

// One wrong value at a time, for the shadow mode.
constexpr int lies = 12;
void tell(spu_context* ctx, u32 destination, u32 stack) {
    switch (lie) {
    case 0: ctx->ls[destination + 4 * rng.below(1024) + 3] ^= 1; break;             // the last bit of a sample
    case 1: ctx->ls[(destination + 4096) & SPU_LS_MASK] ^= 1; break;               // a byte behind the samples
    case 2: ctx->gpr[70 + rng.below(4)]._u32[rng.below(4)] ^= 1; break;            // a position
    case 3: ctx->ls[stack + 32 + rng.below(16)] ^= 1; break;                       // the positions on the stack
    case 4: ctx->gpr[80 + rng.below(4)]._u32[rng.below(4)] ^= 1; break;            // a register of the caller
    case 5: ctx->gpr[1]._u32[3] ^= 16; break;                                      // the stack pointer
    case 6: ctx->pc ^= 4; break;
    case 7: g_spu_trampoline_fn = g_spu_trampoline_fn ? nullptr : spu_indirect_branch; break;
    case 8: ctx->gpr[69]._u32[2] += 64; break;                                     // where the samples end
    case 9: ctx->gpr[16 + rng.below(3)]._u32[rng.below(4)] ^= 1; break;            // a scratch register that is stored later
    case 10: ctx->gpr[100]._u32[1] ^= 1; break;                                    // a register that the routine never touches
    case 11: ctx->event_mask ^= 1; break;
    default: break;
    }
}
} // namespace

extern "C" {
void game_original_pcm_cubic(spu_context* ctx) {
    const u32 destination = ctx->gpr[69]._u32[0], stack = ctx->gpr[1]._u32[0];
    routine(ctx);
    if (lie >= 0) tell(ctx, destination, stack);
}
void spu_0000_at_00EDE500_spu_func_00009D5C(spu_context* ctx) { motorstorm_pcm_cubic(ctx); }
int game_pcm_cubic_code_matches(const spu_context*) { return code_matches; }
void (*spu_lookup(u32 address, int id))(spu_context*) { return address == entry && id == image ? spu_0000_at_00EDE500_spu_func_00009D5C : nullptr; }
int spu_native_owned_observed(void) { return observed; }
int yz_lockstep_enabled(void) { return lockstep; }
void spu_indirect_branch(spu_context*) {}
void spu_ls_watch_slow(u32, int, const std::uint8_t*, u32, u32) {}
void spu_pm_fill_note(spu_context*, u32, const void*, const char*) {}
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
void spu_coh_notify_write(u32) {}
}

namespace {
struct Machine { spu_context context; };
using Context = std::unique_ptr<Machine>;

std::string difference(const spu_context& expected, const spu_context& actual) {
    char text[120];
    for (int r = 0; r < 128; ++r)
        for (int lane = 0; lane < 4; ++lane)
            if (expected.gpr[r]._u32[lane] != actual.gpr[r]._u32[lane]) {
                std::snprintf(text, sizeof text, "r%d lane %d: %08x, not %08x", r, lane, unsigned(actual.gpr[r]._u32[lane]), unsigned(expected.gpr[r]._u32[lane]));
                return text;
            }
    for (u32 at = 0; at < SPU_LS_SIZE; ++at)
        if (expected.ls_store[at] != actual.ls_store[at]) {
            std::snprintf(text, sizeof text, "local store %05x: %02x, not %02x", unsigned(at), unsigned(actual.ls_store[at]), unsigned(expected.ls_store[at]));
            return text;
        }
    constexpr auto rest = offsetof(spu_context, pc);
    return std::memcmp(reinterpret_cast<const char*>(&expected) + rest, reinterpret_cast<const char*>(&actual) + rest, sizeof(spu_context) - rest) ? "the rest of the context" : "";
}

void copy(Context& to, const Context& from) {
    std::memcpy(static_cast<void*>(&to->context), &from->context, sizeof(spu_context));
    to->context.ls = to->context.ls_store;
}

u32 bits(double value) { const float single = float(value); u32 result; std::memcpy(&result, &single, 4); return result; }

struct Place { u32 stack, source, table, destination; };

// A context as the game calls the routine: random bytes everywhere, then what the routine needs.
void fill(Context& machine, const Place& place, int kind) {
    auto& ctx = machine->context;
    std::memset(static_cast<void*>(&ctx), 0, sizeof ctx);
    for (u32 at = 0; at < sizeof ctx.gpr; at += 8) { const auto word = rng.next(); std::memcpy(reinterpret_cast<char*>(ctx.gpr) + at, &word, 8); }
    const u32 quiet = rng.below(4);   // loud, small, mostly silent or silent samples
    for (u32 at = 0; at < SPU_LS_SIZE; at += 8) { const auto word = rng.next(); std::memcpy(ctx.ls_store + at, &word, 8); }
    for (u32 at = place.source; quiet && at + 1 < SPU_LS_SIZE && at < place.source + 0x6000; at += 2) {
        const auto value = std::int16_t(quiet == 1 ? int(rng.below(7)) - 3 : quiet == 2 && !rng.below(9) ? int(rng.below(65536)) - 32768 : 0);
        ctx.ls_store[at] = std::uint8_t(std::uint16_t(value) >> 8);
        ctx.ls_store[at + 1] = std::uint8_t(value);
    }
    ctx.ls = ctx.ls_store;
    ctx.status = rng.below(2) ? SPU_STATUS_RUNNING : SPU_STATUS_STOPPED;   // the runner of a job leaves STOPPED
    ctx.image_id = image;
    ctx.pc = entry;
    ctx.host_depth = rng.below(3);
    ctx.mfc_tag_mask = 6;
    ctx.mfc_tag_status = 14;
    ctx.gpr[1]._u32[0] = place.stack;
    ctx.gpr[80]._u32[0] = place.source;
    ctx.gpr[81]._u32[0] = place.table;
    ctx.gpr[69]._u32[0] = place.destination;
    std::memcpy(ctx.ls + place.table, ctx.ls + 0xfa50, 224);
    ctx.gpr[63] = spu_ls_read128(&ctx, 0xf9f0);
    ctx.gpr[66] = spu_ls_read128(&ctx, 0xf9e0);
    ctx.gpr[67] = spu_ls_read128(&ctx, 0xf9d0);
    ctx.gpr[68] = spu_ls_read128(&ctx, 0xf9c0);
    spu_ls_write32(&ctx, place.stack + 352, return_address);
    // The rate of a sound over 48000, as the game divides them, is the distance of two samples.
    const u32 rate = spu_sf_mul(real(std::int32_t(1 + rng.below(rng.below(4) ? 96000 : 190000)), 0), 0x37aec33eu);
    for (u32 lane = 0; lane < 4; ++lane) {
        ctx.gpr[64]._u32[lane] = half;
        ctx.gpr[74]._u32[lane] = 0;
        ctx.gpr[73]._u32[lane] = lane ? spu_sf_add(ctx.gpr[73]._u32[lane - 1], rate) : 0;
    }
    for (u32 lane = 0; lane < 4; ++lane) ctx.gpr[65]._u32[lane] = spu_sf_mul(rate, 0x40800000u);
    if (kind == 1) for (u32 lane = 0; lane < 4; ++lane) {      // any position, a rate of its own for each lane
        ctx.gpr[73]._u32[lane] = bits(rng.below(1u << 20) / 1024.0);
        ctx.gpr[65]._u32[lane] = bits(rng.below(1u << 16) / 8192.0);
    }
    if (kind == 2) for (u32 lane = 0; lane < 4; ++lane) {      // numbers so small that products of them end at 0
        ctx.gpr[73]._u32[lane] = rng.below(3) ? rng.below(90) << 23 | rng.below(1u << 23) : rng.below(1u << 23);
        ctx.gpr[65]._u32[lane] = rng.below(3) ? rng.below(90) << 23 | rng.below(1u << 23) : 0;
    }
    if (kind == 3) for (u32 lane = 0; lane < 4; ++lane) {      // backwards, down to the first sample at most
        ctx.gpr[73]._u32[lane] = bits(300 + rng.below(500));
        ctx.gpr[65]._u32[lane] = bits(-double(rng.below(1u << 16)) / 65536.0);
    }
    if (kind == 4) for (u32 lane = 0; lane < 4; ++lane) ctx.gpr[73]._u32[lane] = ctx.gpr[65]._u32[lane] = rng.below(2) ? sign : 0;
    for (u32 group = 1; group < 4; ++group)
        for (u32 lane = 0; lane < 4; ++lane)
            ctx.gpr[73 - group]._u32[lane] = kind == 4 ? sign : spu_sf_add(ctx.gpr[74 - group]._u32[lane], ctx.gpr[65]._u32[lane]);
}

Place somewhere() {
    const u32 stack = 0x3d000 + 16 * rng.below(256);
    return {stack, 0x12000 + 16 * rng.below(0x800), stack + 48, 0x24000 + 16 * rng.below(0x800)};
}

// The adapter must give what the routine gives. native: only the scratch registers stay as they were.
bool same(Context& start, bool native, int expected_passes, const char* what) {
    static Context expected = std::make_unique<Machine>(), actual = std::make_unique<Machine>();
    copy(expected, start);
    copy(actual, start);
    const int told = lie;
    lie = -1;
    g_spu_trampoline_fn = nullptr;
    routine(&expected->context);
    for (int r = 2; native && r < 62; ++r)
        if (r < 16 || r > 18) expected->context.gpr[r] = start->context.gpr[r];
    const auto queued = g_spu_trampoline_fn;
    lie = told;
    g_spu_trampoline_fn = nullptr;
    passes = 0;
    const unsigned mode = _mm_getcsr();
    motorstorm_pcm_cubic(&actual->context);
    std::string wrong = difference(expected->context, actual->context);
    if (wrong.empty() && queued != g_spu_trampoline_fn) wrong = "the queued function";
    if (wrong.empty() && _mm_getcsr() != mode) wrong = "the float mode of the caller";
    if (wrong.empty() && passes != expected_passes) wrong = std::to_string(passes) + " passes of the routine, not " + std::to_string(expected_passes);
    if (!wrong.empty() && ++failures < 12) std::printf("FAIL %s: %s\n", what, wrong.c_str());
    return wrong.empty();
}

int run_random(int cases, bool native, int expected_passes) {
    static const char* const names[] = {"rates of the game", "any position", "tiny positions", "backwards", "negative zeros"};
    Context start = std::make_unique<Machine>();
    for (int n = 0; n < cases; ++n) {
        const int kind = n % 5;
        Place place = somewhere();
        if (n % 7 == 0) place.destination = place.source - 4096;                       // the samples end where the source starts
        fill(start, place, kind);
        if (n % 11 == 0) {                                                              // another part of the program owns other code
            start->context.resident_code[0] = {0x2f000, 0x1000, 0, image + 1, 0};
            start->context.resident_code[1] = {0x3000, 0xd000, 0, image, 0};
        }
        const unsigned mode = _mm_getcsr();
        if (n % 3) _mm_setcsr(0xffc0);                                                  // the mode of the lifted code
        same(start, native, expected_passes, names[kind]);
        _mm_setcsr(mode);
    }
    return cases;
}

int run_refused() {
    using Change = std::function<void(spu_context&, Place&)>;
    struct { const char* name; Change change; } const refusals[] = {
        {"halted", [](spu_context& c, Place&) { c.status = SPU_STATUS_STOPPED_BY_HALT; }},
        {"waits for a channel", [](spu_context& c, Place&) { c.status = SPU_STATUS_WAITING_CHANNEL; }},
        {"no image", [](spu_context& c, Place&) { c.image_id = 0; }},
        {"another image", [](spu_context& c, Place&) { c.image_id = image + 1; }},
        {"code of another owner", [](spu_context& c, Place&) { c.resident_code[2] = {0x9000, 0x2000, 0, image + 1, 0}; }},
        {"code at another base", [](spu_context& c, Place&) { c.resident_code[2] = {0x9000, 0x2000, 0, image, 0x100}; }},
        {"a part of the code", [](spu_context& c, Place&) { c.resident_code[2] = {0x9000, 0x1000, 0, image, 0}; }},
        {"a saved interrupt", [](spu_context& c, Place&) { c.irq_saved = 1; }},
        {"an interrupt frame", [](spu_context& c, Place&) { c.irq_frame = &c; }},
        {"a waiting event", [](spu_context& c, Place&) { c.int_enable = 1; c.event_status = c.event_mask = 2; }},
        {"a stalled list", [](spu_context& c, Place&) { c.list_stall_mask = 1; }},
        {"a transfer that runs", [](spu_context& c, Place&) { c.mfc_tag_status = 4; }},
        {"an interpreted range", [](spu_context& c, Place&) { c.interp_span_hi = 0x100; }},
        {"the pass counter", [](spu_context& c, Place&) { c.gpr[74]._u32[2] = 1; }},
        {"the stack off its place", [](spu_context& c, Place&) { c.gpr[1]._u32[0] += 8; }},
        {"the stack at the end", [](spu_context& c, Place&) { c.gpr[1]._u32[0] = SPU_LS_SIZE - 352; }},
        {"the source off its place", [](spu_context& c, Place&) { c.gpr[80]._u32[0] += 2; }},
        {"the source past the end", [](spu_context& c, Place&) { c.gpr[80]._u32[0] += SPU_LS_SIZE; }},
        {"the destination off its place", [](spu_context& c, Place&) { c.gpr[69]._u32[0] += 4; }},
        {"the destination past the end", [](spu_context& c, Place&) { c.gpr[69]._u32[0] = SPU_LS_SIZE - 4080; }},
        {"the first byte order", [](spu_context& c, Place&) { c.gpr[63]._u8[rng.below(16)] ^= 1; }},
        {"the second byte order", [](spu_context& c, Place&) { c.gpr[66]._u8[rng.below(16)] ^= 1; }},
        {"the third byte order", [](spu_context& c, Place&) { c.gpr[67]._u8[rng.below(16)] ^= 1; }},
        {"the fourth byte order", [](spu_context& c, Place&) { c.gpr[68]._u8[rng.below(16)] ^= 1; }},
        {"the factor", [](spu_context& c, Place&) { c.gpr[64]._u32[rng.below(4)] ^= 1; }},
        {"the table on the stack", [](spu_context& c, Place& p) { c.ls[p.table + rng.below(224)] ^= 1; }},
        {"a negative position", [](spu_context& c, Place&) { c.gpr[70 + rng.below(4)]._u32[rng.below(4)] = bits(-0.25); }},
        {"a position that is no number", [](spu_context& c, Place&) { c.gpr[70 + rng.below(4)]._u32[rng.below(4)] = 0x7fc00000u | rng.below(2) << 31; }},
        {"an endless position", [](spu_context& c, Place&) { c.gpr[70 + rng.below(4)]._u32[rng.below(4)] = 0x7f800000u; }},
        {"a position of 2^18", [](spu_context& c, Place&) { c.gpr[70 + rng.below(4)]._u32[rng.below(4)] = 0x48800000u; }},
        {"a step that is no number", [](spu_context& c, Place&) { c.gpr[65]._u32[rng.below(4)] = 0x7fc00000u | rng.below(2) << 31; }},
        {"an endless step", [](spu_context& c, Place&) { c.gpr[65]._u32[rng.below(4)] = 0x7f800000u | rng.below(2) << 31; }},
        {"a step of 2^18", [](spu_context& c, Place&) { c.gpr[65]._u32[rng.below(4)] = 0x48800000u; }},
        {"backwards past the first sample", [](spu_context& c, Place&) { c.gpr[65]._u32[rng.below(4)] = bits(-64); }},
        {"the source runs past the end", [](spu_context& c, Place&) { c.gpr[80]._u32[0] = SPU_LS_SIZE - 0x100; c.gpr[65]._u32[rng.below(4)] = bits(1); }},
        {"samples over the source", [](spu_context& c, Place& p) { c.gpr[69]._u32[0] = p.source - 4080; }},
        {"samples inside the source", [](spu_context& c, Place& p) { c.gpr[69]._u32[0] = p.source + 16; }},
        {"samples over the end of the source", [](spu_context& c, Place& p) {
            // The last sample of the source is found with a constant step of one whole sample.
            for (u32 group = 0; group < 4; ++group) for (u32 lane = 0; lane < 4; ++lane) c.gpr[73 - group]._u32[lane] = bits(group);
            for (u32& step : c.gpr[65]._u32) step = bits(1);
            c.gpr[69]._u32[0] = p.source + (3 + 252 + 3) * 2 / 16 * 16; }},
        {"the source over the positions on the stack", [](spu_context& c, Place& p) {
            // A pass stores its positions there, and a later pass would read them as samples.
            for (u32& step : c.gpr[65]._u32) step = bits(4);
            c.gpr[80]._u32[0] = p.stack - 1024 + 16 * rng.below(60); }},
        {"the table over the positions on the stack", [](spu_context& c, Place& p) {
            c.gpr[81]._u32[0] = p.stack + 32;
            std::memcpy(c.ls + p.stack + 32, c.ls + 0xfa50, 224); }},
        {"samples over the stack", [](spu_context& c, Place& p) { c.gpr[69]._u32[0] = p.stack - 4080; }},
        {"samples over the saved registers", [](spu_context& c, Place& p) { c.gpr[69]._u32[0] = p.stack + 352; }},
        {"samples over a table elsewhere", [](spu_context& c, Place&) { std::memcpy(c.ls + 0x30000, c.ls + 0xfa50, 224); c.gpr[81]._u32[0] = 0x30000; c.gpr[69]._u32[0] = 0x30000 + 208; }},
        {"samples over the program", [](spu_context& c, Place&) { c.gpr[69]._u32[0] = 0x3000 - 4080; }},
        {"samples over the tables of the program", [](spu_context& c, Place&) { c.gpr[69]._u32[0] = 0x10390; }},
        {"another return address", [](spu_context& c, Place& p) { spu_ls_write32(&c, p.stack + 352, return_address + 4); }},
        {"changed code", [](spu_context&, Place&) { code_matches = 0; }},
        {"an observer", [](spu_context&, Place&) { observed = 1; }},
        {"the lockstep mode", [](spu_context&, Place&) { lockstep = 1; }},
        {"a watched address", [](spu_context&, Place&) { g_spu_ls_watch_n = 1; }},
        {"the probe of low reads", [](spu_context&, Place&) { g_spu_ls_probe = 1; }},
        {"the probe of changed code", [](spu_context&, Place&) { g_spu_smc_watch = 1; }},
    };
    Context start = std::make_unique<Machine>();
    int count = 0;
    for (const auto& refusal : refusals)
        for (int n = 0; n < 6; ++n, ++count) {
            Place place = somewhere();
            fill(start, place, n % 2);
            refusal.change(start->context, place);
            same(start, false, 64, refusal.name);
            code_matches = 1;
            observed = lockstep = g_spu_ls_watch_n = g_spu_ls_probe = g_spu_smc_watch = 0;
        }
    return count;
}

void set_option(const char* name, const char* value) {
#if defined(_WIN32)
    _putenv_s(name, value);
#else
    if (*value) setenv(name, value, 1); else unsetenv(name);
#endif
}
} // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    const std::string mode = argc > 1 ? argv[1] : "";
    g_spu_ls_gate = g_spu_ls_probe = g_spu_smc_watch = 0;
    int count = 0;
    if (mode == "native") count = run_random(1500, true, 0);
    else if (mode == "refused") count = run_refused();
    else if (mode == "reference") count = run_random(200, false, 64);
    else if (mode == "statistics") count = run_random(100, false, 64);   // SPU_INTERP_STATS was set before the start
    else if (mode == "shadow") count = run_random(300, true, 64);        // the routine runs on a copy
    else if (mode == "once") {
        // An option is read when the first sound arrives, not for every sound.
        count = run_random(20, true, 0);
        set_option("SPU_INTERP_STATS", "1");
        count += run_random(20, true, 0);
    } else if (mode == "lie" && argc > 2) {
        lie = std::atoi(argv[2]);
        if (lie >= lies) { std::printf("lies: %d\n", lies); return 3; }
        count = run_random(5, true, 64);
    } else return 2;
    std::printf(failures ? "%s: %d contexts, %d failures\n" : "%s: passed, %d contexts, %d failures\n", mode.c_str(), count, failures);
    return failures ? 1 : 0;
}

/* MS_NATIVE_OCCLUDERS: two parts of each visibility job (SPU image 210, debug US) without lifted code.
 *
 *   0       off (default)
 *   shadow  the lifted code runs, and each result is compared with the native one
 *   1       native
 *
 * 1. The occluder stage, 0x4C80 to 0x5957 (visibility_occluders.c). It reads main memory directly.
 * 2. The test of each chosen occluder behind each other one, 0xF084 to 0xF337. The job does nothing with
 *    its result: none of its blocks stores, and the code behind it takes over the number of occluders only,
 *    which the test does not change. The native form is the way past it.
 *
 * scripts/native_game_binding.py renames the lifted functions to game_original_... and lets the lifted
 * symbols call this file. Each call compares the code and the constants in the local store first. */
#include "visibility_occluders.h"
#include "spu_context.h"
#include "spu_inplace_merge.h"
#include "spu_jobmod_identity.h"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

extern "C" {
void game_original_visibility_occluders(spu_context*);
void game_original_visibility_hidden(spu_context*);
void motorstorm_visibility_occluders(spu_context*);
void motorstorm_visibility_hidden(spu_context*);
void jobmod_056ac0eea1a6_e12270_spu_func_0000F084(spu_context*); /* the test, by its lifted name: calls this file */
void jobmod_056ac0eea1a6_e12270_spu_func_0000F338(spu_context*); /* behind the test */
/* Generated beside the renamed functions: the windows of code and constants are those of the disc. */
int game_visibility_occluders_code_matches(const spu_context*);
int game_visibility_hidden_code_matches(const spu_context*);
extern uint8_t* vm_base;
extern unsigned char g_vm_page_bitmap[65536 / 8]; /* spu_vm_pagemap.c: one bit for each 64 KiB that the DMA code knows */
uint32_t sysmem_spu_alias_fixup(uint32_t);
}

namespace {
enum class Mode { reference, shadow, native };
constexpr uint32_t kReturn = 0x44f8, kFrame = 592, kBehindTest = 0xf338;
constexpr uint32_t kBodies = 0x166b0, kBuffers = 0x27010, kLowestStack = 0x3b000;

struct State {
    const Mode mode = [] {
        const char* text = std::getenv("MS_NATIVE_OCCLUDERS");
        if (!text || !std::strcmp(text, "0")) return Mode::reference;
        if (!std::strcmp(text, "1")) return Mode::native;
        if (!std::strcmp(text, "shadow")) return Mode::shadow;
        std::fputs("[native-occluders] MS_NATIVE_OCCLUDERS must be 0, shadow or 1\n", stderr);
        std::abort();
    }();
    std::atomic<unsigned long long> completed{0}, fallbacks{0}, compared{0}, tests{0};
};
State& state() { static State value; return value; }

[[noreturn]] void fail(const char* message) {
    std::fprintf(stderr, "NATIVE_OCCLUDERS_ERROR %s\n", message);
    std::abort();
}

/* Why the lifted stage has to run, or null. The stage has no channel and no interrupt of its own here. */
const char* refusal(const spu_context* ctx) {
    if (ctx->ls != ctx->ls_store) return "local-store ownership";
    if (ctx->irq_saved || !ctx->int_enable) return "interrupt state";
    if (ctx->status != SPU_STATUS_RUNNING) return "run state";
    const volatile uint32_t& events = ctx->event_status;
    if (ctx->list_stall_mask || (events & ctx->event_mask)) return "pending event";
    if (g_spu_ls_watch_n > 0) return "local-store watch";
    if ((ctx->gpr[0]._u32[0] & SPU_LS_MASK) != kReturn) return "caller";
    const uint32_t stack = ctx->gpr[1]._u32[0], arena = ctx->gpr[3]._u32[0];
    if ((stack & 15) || stack < kLowestStack || stack > SPU_LS_SIZE - 32) return "stack";
    if (arena < kBuffers || arena > SPU_LS_SIZE - 20) return "allocator";
    if (!game_visibility_occluders_code_matches(ctx)) return "code";
    return nullptr;
}

/* The bytes that a GET would bring. A page that the DMA code has not used yet has no bit: the lifted stage
 * runs once then, and its commands set it. */
int read_memory(uint32_t local_address, uint32_t address, uint32_t size, void* owner) {
    address = sysmem_spu_alias_fixup(address);
    const uint64_t last = static_cast<uint64_t>(address) + size - 1;
    if (last > 0xffffffffu) return 0;
    for (uint32_t page : {address >> 16, static_cast<uint32_t>(last >> 16)})
        if (!(g_vm_page_bitmap[page >> 3] >> (page & 7) & 1)) return 0;
    std::memcpy(static_cast<uint8_t*>(owner) + local_address, vm_base + address, size);
    return 1;
}

bool run_native(spu_context* ctx) {
    const uint32_t arena = ctx->gpr[3]._u32[0], first = stage_be32(ctx->ls + arena + 12);
    if (!motorstorm_visibility_occluder_stage(ctx->ls, arena, read_memory, ctx->ls)) return false;
    /* SPU_INPLACE_MERGE: what it remembers of the buffers ends here, as with the commands of the lifted stage. */
    const uint32_t end = stage_be32(ctx->ls + arena + 12);
    if (end > first) spu_ipm_invalidate(ctx, first, end - first);
    return true;
}

/* The lifted stage on the live context, the native one on a copy of the local store from before. */
void run_both(spu_context* ctx) {
    auto before = std::make_unique<spu_context>();
    std::memcpy(before.get(), ctx, sizeof(*ctx));
    uint8_t* const native = before->ls_store;
    const uint32_t stack = ctx->gpr[1]._u32[0], arena = ctx->gpr[3]._u32[0];
    const bool ran = motorstorm_visibility_occluder_stage(native, arena, read_memory, native);
    game_original_visibility_occluders(ctx);
    spu_drain_call(ctx, kReturn);
    if (!ran) { ++state().fallbacks; return; }
    /* A function keeps r0, r1 and r80 to r127. The rest is free, and so is its own dead frame and the link
     * slot in the frame of its caller. */
    if (std::memcmp(before->gpr, ctx->gpr, 2 * sizeof(ctx->gpr[0])) ||
        std::memcmp(&before->gpr[80], &ctx->gpr[80], 48 * sizeof(ctx->gpr[0]))) fail("the lifted stage changed a saved register");
    for (uint32_t i = 0; i < SPU_LS_SIZE; ++i) {
        if (native[i] == ctx->ls[i] || (i >= stack - kFrame && i < stack) || (i >= stack + 16 && i < stack + 32)) continue;
        std::fprintf(stderr, "NATIVE_OCCLUDERS_SHADOW_MISMATCH address=0x%05X native=%02X lifted=%02X bodies=%u\n", i,
                     native[i], ctx->ls[i], stage_be32(ctx->ls + kBodies));
        std::abort();
    }
    const auto count = ++state().compared;
    if (count == 1 || count % 4096 == 0)
        std::fprintf(stderr, "[native-occluders] SHADOW compared=%llu fallbacks=%llu\n", count, state().fallbacks.load());
}

/* The lifted test runs up to its end. Then the local store and the registers that live on are as before. */
void run_test(spu_context* ctx) {
    auto before = std::make_unique<spu_context>();
    std::memcpy(before.get(), ctx, sizeof(*ctx));
    for (void (*next)(spu_context*) = game_original_visibility_hidden; (ctx->pc & SPU_LS_MASK) != kBehindTest;) {
        g_spu_trampoline_fn = nullptr;
        next(ctx);
        next = g_spu_trampoline_fn;
        if (!next) fail("the test of hidden occluders stopped");
        /* It starts anew for each occluder. */
        if (next == jobmod_056ac0eea1a6_e12270_spu_func_0000F084) next = game_original_visibility_hidden;
    }
    if (std::memcmp(before->ls_store, ctx->ls_store, sizeof(ctx->ls_store)) ||
        std::memcmp(before->gpr, ctx->gpr, 2 * sizeof(ctx->gpr[0])) ||
        std::memcmp(&before->gpr[21], &ctx->gpr[21], sizeof(ctx->gpr[0])) ||
        std::memcmp(&before->gpr[80], &ctx->gpr[80], 48 * sizeof(ctx->gpr[0]))) fail("the test of hidden occluders changed something");
    const auto count = ++state().tests;
    if (count == 1 || count % 4096 == 0) std::fprintf(stderr, "[native-occluders] SHADOW tests=%llu\n", count);
}
} // namespace

extern "C" void motorstorm_visibility_occluders(spu_context* ctx) {
    State& s = state();
    if (s.mode == Mode::reference) { game_original_visibility_occluders(ctx); return; }
    const char* reason = refusal(ctx);
    if (!reason && s.mode == Mode::shadow) { run_both(ctx); return; }
    if (!reason && !run_native(ctx)) reason = "bodies or memory";
    if (reason) {
        const auto count = ++s.fallbacks;
        if (count <= 8 || count % 4096 == 0)
            std::fprintf(stderr, "[native-occluders] ORIGINAL fallback=%llu reason=%s bodies=%u\n", count, reason, stage_be32(ctx->ls + kBodies));
        game_original_visibility_occluders(ctx);
        return;
    }
    const auto count = ++s.completed;
    if (count == 1 || count % 65536 == 0)
        std::fprintf(stderr, "[native-occluders] completed=%llu fallbacks=%llu\n", count, s.fallbacks.load());
    SPU_RET(ctx);
}

extern "C" void motorstorm_visibility_hidden(spu_context* ctx) {
    const State& s = state();
    if (s.mode == Mode::reference || ctx->ls != ctx->ls_store || !game_visibility_hidden_code_matches(ctx)) {
        game_original_visibility_hidden(ctx);
        return;
    }
    if (s.mode == Mode::shadow) run_test(ctx);
    ctx->pc = kBehindTest;
    g_spu_trampoline_fn = jobmod_056ac0eea1a6_e12270_spu_func_0000F338;
}

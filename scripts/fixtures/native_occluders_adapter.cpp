/* The adapter of the native occluder stage (visibility_occluders_adapter.cpp) beside authored stand-ins for the
 * lifted functions, the stage and the runtime. The first argument names the scenario, the environment the mode.
 * The lines of the adapter (the mode, the totals at exit) are read by the check script. */
#include "visibility_occluders_adapter.cpp"
#include <string>
#include <vector>

extern "C" {
uint8_t* vm_base;
unsigned char g_vm_page_bitmap[65536 / 8];
SPU_THREAD_LOCAL void (*g_spu_trampoline_fn)(spu_context*);
int g_spu_ls_watch_n;
}

namespace {
int failed;
void expect(bool ok, const char* text) {
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s\n", text);
    failed = 1;
}
std::string calls;
bool same_code = true, stage_runs = true, merge = false, drain_fails = false;
int different = -1, stops_at = 2, test_writes = -1;
uint32_t wanted = 0x120000, wanted_size = 64;
spu_ipm_state records;
constexpr uint32_t kStack = 0x3ee00, kArena = 0x3f270, kFirst = 0x27100, kEnd = 0x27800;

spu_context* fresh() {
    static auto ctx = std::make_unique<spu_context>();
    std::memset(ctx.get(), 0, sizeof(spu_context));
    ctx->ls = ctx->ls_store;
    ctx->int_enable = 1;
    ctx->status = SPU_STATUS_RUNNING;
    ctx->host_depth = 1;
    ctx->pc = 0x4420;
    for (int r = 0; r < 128; ++r) for (int i = 0; i < 4; ++i) ctx->gpr[r]._u32[i] = 0x1000u * r + i;
    for (int i = 0; i < 4; ++i) { ctx->gpr[0]._u32[i] = 0x44f8; ctx->gpr[1]._u32[i] = kStack; ctx->gpr[3]._u32[i] = kArena; }
    const uint32_t next = __builtin_bswap32(kFirst);
    std::memcpy(ctx->ls + kArena + 12, &next, 4);
    calls.clear();
    g_spu_trampoline_fn = nullptr;
    return ctx.get();
}
/* What the stage does, for the lifted one and the native one: it reads, the next free address moves and one byte changes. */
void work(uint8_t* ls) {
    std::memcpy(ls + 0x27100, vm_base + 0x120000, 64);
    const uint32_t next = __builtin_bswap32(kEnd);
    std::memcpy(ls + kArena + 12, &next, 4);
    ls[0x1bbe0] = 7;
}
void block(spu_context* ctx) {   /* one more block of the lifted stage or of the test */
    calls += "block ";
    ctx->pc = drain_fails ? 0x4420 : 0x44f8;   /* an interrupt handler or a stop ends the stage elsewhere */
}
void part(spu_context* ctx) {    /* a block of the test, which has two occluders here */
    calls += "part ";
    if (test_writes >= 0) ctx->ls[test_writes] = 9;
    if (stops_at == 1) return;
    if (ctx->gpr[17]._u32[0] == 0x11001u) {
        ctx->pc = 0xf084;
        g_spu_trampoline_fn = jobmod_056ac0eea1a6_e12270_spu_func_0000F084;
        return;
    }
    ctx->pc = kBehindTest;
    g_spu_trampoline_fn = jobmod_056ac0eea1a6_e12270_spu_func_0000F338;
}
} // namespace

extern "C" {
void spu_indirect_branch(spu_context*) {}
void jobmod_056ac0eea1a6_e12270_spu_func_0000F084(spu_context* ctx) { motorstorm_visibility_hidden(ctx); }   /* as the binding script writes it */
void jobmod_056ac0eea1a6_e12270_spu_func_0000F338(spu_context*) { calls += "behind "; }
uint32_t sysmem_spu_alias_fixup(uint32_t ea) { return ea & 0x3fffffffu; }
void spu_drain_call(spu_context* ctx, uint32_t to) {
    calls += "drain ";
    while (g_spu_trampoline_fn) { auto next = g_spu_trampoline_fn; g_spu_trampoline_fn = nullptr; next(ctx); }
    if (!drain_fails) expect(ctx->pc == to, "the lifted stage ends at its caller");
}
int game_visibility_occluders_code_matches(const spu_context*) { return same_code; }
int game_visibility_hidden_code_matches(const spu_context*) { return same_code; }
void game_original_visibility_occluders(spu_context* ctx) {
    calls += "original ";
    work(ctx->ls);
    std::memset(ctx->ls + kStack - 592, 0x55, 592);   /* its own frame */
    std::memset(ctx->ls + kStack + 16, 0x66, 16);     /* the link slot of the caller */
    for (int r = 2; r < 80; ++r) ctx->gpr[r]._u32[0] = 0;
    if (different == 1000000) ctx->gpr[90]._u32[2] ^= 1;
    else if (different >= 0) ctx->ls[different] ^= 1;
    g_spu_trampoline_fn = block;
}
void game_original_visibility_hidden(spu_context* ctx) {
    calls += "test ";
    ctx->gpr[17]._u32[0]++;
    if (stops_at == 0) return;
    ctx->pc = 0xf0e0;
    g_spu_trampoline_fn = part;
}
int motorstorm_visibility_occluder_stage(uint8_t* ls, unsigned arena, MotorstormOccluderRead read, void* owner, MotorstormOccluderRefusal* refusal) {
    calls += "stage ";
    expect(arena == kArena && owner == ls, "the stage gets the local store and the allocator");
    if (!stage_runs) { *refusal = OCCLUDER_NO_BODY; return 0; }
    if (!read(0x27100, wanted, wanted_size, owner)) { *refusal = OCCLUDER_NO_MEMORY; return 0; }
    work(ls);
    return 1;
}
spu_ipm_state* spu_ipm_for(spu_context*) { return &records; }
int spu_ipm_on(void) { return merge; }
int spu_ipm_image_allowed(int) { return 1; }
int spu_ipm_learned(uint64_t, int, int) { return 0; }
void spu_ipm_learn(uint64_t, int) {}
long long g_spu_ipm_stat[4];
void spu_ls_watch_slow(uint32_t, int, const uint8_t*, uint32_t, uint32_t) {}
void spu_pm_fill_note(spu_context*, uint32_t, const void*, const char*) {}
void spu_coh_notify_write(uint32_t) {}
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
void spu_lockguard_check(spu_context*, uint32_t, const uint8_t*, uint32_t, const char*) {}
}

int main(int count, char** arguments) {
    const std::string what = count > 1 ? arguments[1] : "";
    std::vector<uint8_t> main_memory(0x200000);
    for (size_t i = 0; i < main_memory.size(); ++i) main_memory[i] = static_cast<uint8_t>(i * 7 + (i >> 8));
    vm_base = main_memory.data();
    g_vm_page_bitmap[0x12 >> 3] |= 1 << (0x12 & 7);
    if (what == "off") {
        spu_context* ctx = fresh();
        motorstorm_visibility_occluders(ctx);
        expect(calls == "original " && g_spu_trampoline_fn == block, "off: the lifted stage runs as before");
        ctx = fresh();
        motorstorm_visibility_hidden(ctx);
        expect(calls == "test " && g_spu_trampoline_fn == part, "off: the lifted test runs as before");
    } else if (what == "native") {
        spu_context* ctx = fresh();
        motorstorm_visibility_occluders(ctx);
        expect(calls == "stage " && ctx->pc == 0x44f8 && !g_spu_trampoline_fn, "native: the stage returns to its caller");
        expect(!std::memcmp(ctx->ls + 0x27100, vm_base + 0x120000, 64), "a read copies main memory");
        for (int r = 0; r < 128; ++r) expect(ctx->gpr[r]._u32[1] == (r == 0 ? 0x44f8u : r == 1 ? kStack : r == 3 ? kArena : 0x1000u * r + 1), "native: no register changes");
        ctx = fresh();
        ctx->host_depth = 0;
        motorstorm_visibility_occluders(ctx);
        expect(g_spu_trampoline_fn == spu_indirect_branch, "native: without a host caller the return is a branch");
        wanted = 0x40120000; ctx = fresh(); motorstorm_visibility_occluders(ctx);
        expect(calls == "stage ", "a read follows the alias of the memory");
        wanted = 0x12ffe0; ctx = fresh(); motorstorm_visibility_occluders(ctx);
        expect(calls == "stage original ", "a read that ends in an unknown page is left to the lifted stage");
        wanted = 0x130000; ctx = fresh(); motorstorm_visibility_occluders(ctx);
        expect(calls == "stage original ", "an unknown page is left to the lifted stage");
        g_vm_page_bitmap[0x13 >> 3] |= 1 << (0x13 & 7);
        wanted = 0x12ffe0; ctx = fresh(); motorstorm_visibility_occluders(ctx);
        expect(calls == "stage ", "a read over two known pages runs");
        wanted = 0x120000; stage_runs = false; ctx = fresh(); motorstorm_visibility_occluders(ctx);
        expect(calls == "stage original " && g_spu_trampoline_fn == block, "a refused list runs lifted");
        stage_runs = true;
        /* what the in-place merge remembers of the buffers ends, and nothing else does */
        merge = true;
        records.records[3] = {0x500000, kFirst + 0x40, 16, 0, nullptr, 1};
        records.records[5] = {0x600000, kEnd, 16, 0, nullptr, 1};
        records.active_mask = 1u << 3 | 1u << 5;
        ctx = fresh(); ctx->policy_mode = 1; motorstorm_visibility_occluders(ctx);
        expect(calls == "stage " && !records.records[3].has && records.records[5].has && records.active_mask == 1u << 5, "the merge forgets the buffers only");
        merge = false;
        const auto lifted = [&](const char* text) { motorstorm_visibility_occluders(ctx); expect(calls == "original ", text); };
        ctx = fresh(); ctx->irq_saved = 1; lifted("inside of an interrupt the stage runs lifted");
        ctx = fresh(); ctx->int_enable = 0; lifted("without interrupts the stage runs lifted");
        ctx = fresh(); ctx->status = 0; lifted("a stopped SPU runs lifted");
        ctx = fresh(); ctx->list_stall_mask = 4; lifted("with a waiting DMA list the stage runs lifted");
        ctx = fresh(); ctx->event_mask = 2; ctx->event_status = 2; lifted("with a pending event the stage runs lifted");
        ctx = fresh(); g_spu_ls_watch_n = 1; lifted("under a watch the stage runs lifted"); g_spu_ls_watch_n = 0;
        ctx = fresh(); ctx->gpr[0]._u32[0] = 0x4500; lifted("for another caller the stage runs lifted");
        ctx = fresh(); ctx->gpr[1]._u32[0] = kStack + 8; lifted("with another stack the stage runs lifted");
        ctx = fresh(); ctx->gpr[1]._u32[0] = 0x3aff0; lifted("with a low stack the stage runs lifted");
        ctx = fresh(); ctx->gpr[3]._u32[0] = 0x26000; lifted("with an allocator in the data the stage runs lifted");
        ctx = fresh(); same_code = false; lifted("other code runs lifted");
        ctx = fresh(); motorstorm_visibility_hidden(ctx);
        expect(calls == "test ", "another test runs lifted");
        same_code = true;
        ctx = fresh(); ctx->pc = 0xf084; motorstorm_visibility_hidden(ctx);
        expect(calls.empty() && ctx->pc == 0xf338 && g_spu_trampoline_fn == jobmod_056ac0eea1a6_e12270_spu_func_0000F338, "native: the way goes past the test");
        expect(state().tests_skipped == 1, "native: the lifted test that does not run is counted");
        ctx = fresh(); ctx->ls = vm_base; motorstorm_visibility_hidden(ctx);
        expect(calls == "test ", "with a local store of someone else the test runs lifted");
    } else if (what == "mode") {
        motorstorm_visibility_occluders(fresh());
        return 0;   /* the value has to end the process before */
    } else {   /* shadow, with one deviation */
        if (what == "shadow-byte") different = 0x1bbe5;
        if (what == "shadow-register") different = 1000000;
        if (what == "shadow-refused") stage_runs = false, different = 0x1bbe5;
        if (what == "drain-fails") different = 0x1bbe5, drain_fails = true;
        if (what == "test-writes") test_writes = 0x26940;
        if (what == "test-stops") stops_at = 0;
        if (what == "test-stops-later") stops_at = 1;
        spu_context* ctx = fresh();
        motorstorm_visibility_occluders(ctx);
        if (drain_fails)
            expect(calls == "stage original drain block " && ctx->pc == 0x4420 && state().compared == 0 && state().by_cause[unsigned(Cause::drain)] == 1,
                   "shadow: a lifted stage that does not return counts as a fallback, without a comparison");
        else
            expect(calls == "stage original drain block " && ctx->pc == 0x44f8 && !g_spu_trampoline_fn, "shadow: both stages run and the lifted one counts");
        expect(ctx->ls[kStack - 20] == 0x55, "shadow: the live local store is that of the lifted stage");
        ctx = fresh();
        ctx->pc = 0xf084;
        motorstorm_visibility_hidden(ctx);
        expect(calls == "test part test part " && ctx->pc == 0xf338 && g_spu_trampoline_fn == jobmod_056ac0eea1a6_e12270_spu_func_0000F338, "shadow: the test runs to its end");
        expect(state().tests == 1, "shadow: the whole test is one comparison");
    }
    if (!failed) std::printf("PASS %s\n", what.c_str());
    return failed;
}

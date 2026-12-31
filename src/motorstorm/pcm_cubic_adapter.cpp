#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "spu_context.h"
#include "spu_lockstep.h"
#include "spu_native_owned.h"
#include "native_cpu.h"
#include "pcm_cubic.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <immintrin.h>
#include <memory>
#include <span>
#include <stdexcept>
#include <utility>

extern "C" {
void game_original_pcm_cubic(spu_context*);
void motorstorm_pcm_cubic(spu_context*);
void spu_0000_at_00EDE500_spu_func_00009D5C(spu_context*);
int game_pcm_cubic_code_matches(const spu_context*);
void (*spu_lookup(std::uint32_t, int))(spu_context*);
}

namespace {
using namespace motorstorm::game;
enum class Mode { reference, shadow, native };

// A line of the log. The caller is lifted code: its float mode stays as it is.
template <class... Values> void report(const char* format, Values... values) {
    const auto csr = _mm_getcsr();
    std::fprintf(stderr, format, values...);
    _mm_setcsr(csr);
}

struct Policy {
    Mode mode = Mode::reference;
    bool cpu = supports_native_world_transforms();
    // The statistics count lifted code. The option is read once: this adapter runs
    // for every sound that plays, and getenv compares the name with each variable
    // of the environment. That was a quarter of the time of a native call.
    bool statistics = std::getenv("SPU_INTERP_STATS") != nullptr;
    std::atomic<unsigned long long> calls{0}, completed{0}, compared{0}, fallback{0};
    Policy() {
        const auto text = std::getenv("MS_NATIVE_PCM_CUBIC");
        if (!text || !std::strcmp(text, "0")) {}
        else if (!std::strcmp(text, "shadow")) mode = Mode::shadow;
        else if (!std::strcmp(text, "1")) mode = Mode::native;
        else throw std::invalid_argument("MS_NATIVE_PCM_CUBIC must be 0, shadow or 1");
        report("[native-pcm] mode=%s cpu=%d\n", text ? text : "0", int(cpu));
    }
};
Policy& policy() { static Policy value; return value; }

// The registers that hold intermediate values of the last pass when the routine
// returns. The native form leaves them as they were. Nothing reads them: a scan
// of the whole mixer from the return address on, through every call and every
// caller, finds only code that writes them first. r16 to r18 are not in this
// list, because the debug print of the mixer stores them.
constexpr bool scratch(unsigned r) { return (r >= 2 && r <= 15) || (r >= 19 && r <= 61); }

bool overlaps(std::uint32_t a, std::uint32_t an, std::uint32_t b, std::uint32_t bn) {
    return a < std::uint64_t(b) + bn && b < std::uint64_t(a) + an;
}

struct Prepared {
    PcmCubicState phase;
    std::uint32_t stack, source, bytes, destination;
};

const char* prepare(spu_context* ctx, Prepared& p) {
    if (!policy().cpu) return "CPU/OS";
    if (!ctx) return "ctx_null";
    /* A raw SPU points ls at live guest memory (spu_context.h). A private
     * snapshot would then not hold the live local store. */
    if (ctx->ls != ctx->ls_store) return "ctx_ls";
    /* The lifted job runner (spu_run_lifted_job_abi_result) runs lifted code
     * with the status set by spu_context_init, SPU_STATUS_STOPPED. RUNNING is
     * set only after a blocking channel wait wakes the context. A halted, a
     * stopped and a channel-waiting context stay refused. */
    if (ctx->status != SPU_STATUS_RUNNING && ctx->status != SPU_STATUS_STOPPED)
        return "ctx_status";
    if (ctx->image_id <= 0 || spu_lookup(0x9d5c, ctx->image_id) != spu_0000_at_00EDE500_spu_func_00009D5C)
        return "registered image";
    for (const auto& owner : ctx->resident_code) {
        if (0x9d5cu >= owner.lsa && std::uint64_t(0x9d5c) < std::uint64_t(owner.lsa) + owner.size) {
            if (owner.image_id != ctx->image_id || owner.rel ||
                std::uint64_t(owner.lsa) + owner.size < 0xa1d0) return "resident owner";
            break;
        }
    }
    if (ctx->irq_frame || ctx->irq_saved || ctx->list_stall_mask ||
        (ctx->mfc_tag_status & ctx->mfc_tag_mask) != ctx->mfc_tag_mask ||
        (ctx->int_enable && (ctx->event_status & ctx->event_mask))) return "IRQ/DMA/event";
    if (ctx->interp_span_lo || ctx->interp_span_hi) return "interpreter scope";
    if (g_spu_ls_watch_n || g_spu_ls_probe || g_spu_smc_watch ||
        spu_native_owned_observed() || yz_lockstep_enabled() ||
        policy().statistics) return "execution observer";
    if (!game_pcm_cubic_code_matches(ctx)) return "code/table identity";
    for (unsigned i = 0; i < 4; ++i) if (ctx->gpr[74]._u32[i]) return "loop entry";
    const auto stack = ctx->gpr[1]._u32[0], source = ctx->gpr[80]._u32[0];
    const auto table = ctx->gpr[81]._u32[0];
    p.stack = stack;
    p.source = source;
    p.destination = ctx->gpr[69]._u32[0];
    if ((stack | source | table | p.destination) & 15u ||
        stack > SPU_LS_SIZE - 368 || table > SPU_LS_SIZE - 224 ||
        source >= SPU_LS_SIZE || p.destination > SPU_LS_SIZE - 4096) return "LS bounds/alignment";
    // The only call of the routine returns here, and scratch() is about this place.
    if (spu_ls_read32(ctx, stack + 352) != 0xa5e0) return "return address";
    for (auto pair : {std::pair{63u, 0xf9f0u}, {66u, 0xf9e0u}, {67u, 0xf9d0u}, {68u, 0xf9c0u}}) {
        const auto expected = spu_ls_read128(ctx, pair.second);
        if (std::memcmp(&expected, &ctx->gpr[pair.first], 16)) return "shuffle state";
    }
    for (auto bits : ctx->gpr[64]._u32) if (bits != 0x3f000000u) return "coefficient";
    if (std::memcmp(ctx->ls + table, ctx->ls + 0xfa50, 224)) return "sample permutation table";
    for (unsigned group = 0; group < 4; ++group)
        std::memcpy(p.phase.positions.data() + group * 4, &ctx->gpr[73 - group], 16);
    std::memcpy(p.phase.advance.data(), &ctx->gpr[65], 16);
    const auto count = pcm_cubic_window(p.phase, 64);
    if (!count) return "positions";
    if (count > (SPU_LS_SIZE - source) / 2) return "PCM window";
    const auto bytes = std::uint32_t(count * 2);
    p.bytes = bytes;
    if (overlaps(p.destination, 4096, source, bytes) ||
        overlaps(p.destination, 4096, stack, 368) ||
        overlaps(p.destination, 4096, table, 224) ||
        overlaps(p.destination, 4096, 0x3000, 0xd3a0)) return "output alias";
    // The routine stores its positions on the stack in every pass. A later pass
    // must not find them in its samples or in its table.
    if (overlaps(stack + 32, 16, source, bytes) || overlaps(stack + 32, 16, table, 224)) return "stack alias";
    return nullptr;
}

// The end of the routine: its stack frame closes, the registers of the caller
// come back, and it returns as lifted code does.
void leave(spu_context* ctx) {
    for (auto& word : ctx->gpr[1]._u32) word += 336;
    const auto stack = ctx->gpr[1]._u32[0];
    for (unsigned i = 0; i < 4; ++i) ctx->gpr[80 + i] = spu_ls_read128(ctx, stack - 16 * (i + 1));
    ctx->gpr[0] = spu_ls_read128(ctx, stack + 16);
    SPU_RET(ctx);
}

// The admitted sound, from the local store to the local store. The rules of
// prepare include every rule of the resampler, so it changes nothing or all.
void commit(spu_context* ctx, const Prepared& p) {
    const std::span<const std::uint8_t> source(ctx->ls + p.source, p.bytes);
    const std::span<std::uint8_t> output(ctx->ls + p.destination, 4096);
    auto phase = p.phase;
    resample_pcm16_cubic(source, phase, output.first(4032));
    const auto last = phase.positions;
    resample_pcm16_cubic(source, phase, output.last(64));

    // r16 and r17: half the difference of the source samples around each of the
    // last eight samples. r18: the source sample before each of the last four.
    // All of them are exact.
    const auto csr = _mm_getcsr();
    const auto sample = [&](unsigned i, unsigned k) {
        const auto at = 2 * (static_cast<std::size_t>(last[i]) + k);
        return static_cast<std::int16_t>(source[at] << 8 | source[at + 1]);
    };
    for (unsigned lane = 0; lane < 4; ++lane) {
        ctx->gpr[16]._f32[lane] = 0x1p-16f * float(sample(8 + lane, 2) - sample(8 + lane, 0));
        ctx->gpr[17]._f32[lane] = 0x1p-16f * float(sample(12 + lane, 2) - sample(12 + lane, 0));
        ctx->gpr[18]._f32[lane] = 0x1p-15f * float(sample(12 + lane, 1));
    }
    _mm_setcsr(csr);

    for (unsigned group = 0; group < 4; ++group)
        std::memcpy(ctx->gpr[73 - group]._u32, phase.positions.data() + group * 4, 16);
    spu_ls_write128(ctx, p.stack + 32, ctx->gpr[73]);
    for (unsigned lane = 0; lane < 4; ++lane) {
        ctx->gpr[69]._u32[lane] += 4096;
        ctx->gpr[74]._u32[lane] = 64;
        ctx->gpr[62]._u32[lane] = ~0u;
    }
    leave(ctx);
}

void execute(spu_context* ctx) {
    auto& control = policy(); ++control.calls;
    if (control.mode == Mode::reference) { game_original_pcm_cubic(ctx); return; }
    Prepared prepared;
    if (const auto reason = prepare(ctx, prepared)) {
        if (++control.fallback == 1) report("[native-pcm] fallback=%s\n", reason);
        game_original_pcm_cubic(ctx); return;
    }
    if (control.mode == Mode::shadow) {
        const auto csr = _mm_getcsr();
        auto reference = std::make_unique<spu_context>();
        auto native = std::make_unique<spu_context>();
        std::memcpy(reference.get(), ctx, sizeof(*ctx));
        std::memcpy(native.get(), reference.get(), sizeof(*ctx));
        reference->ls = reference->ls_store; native->ls = native->ls_store;
        const auto queued = g_spu_trampoline_fn;
        game_original_pcm_cubic(reference.get());
        const auto reference_queue = g_spu_trampoline_fn;
        const auto reference_csr = _mm_getcsr();
        g_spu_trampoline_fn = queued;
        _mm_setcsr(csr);
        commit(native.get(), prepared);
        // Everything but the scratch registers must agree: the other registers, the
        // whole local store and the rest of the context. The low six bits of the
        // MXCSR collect the exceptions of the host. The guest cannot read them: its
        // own status register always gives zero (spu_fscrrd).
        reference->ls = native->ls;
        for (unsigned r = 0; r < 128; ++r) if (scratch(r)) native->gpr[r] = reference->gpr[r];
        if (std::memcmp(reference.get(), native.get(), sizeof(*ctx)) ||
            g_spu_trampoline_fn != reference_queue || (_mm_getcsr() ^ reference_csr) & ~0x3fu)
            throw std::runtime_error("PCM cubic shadow state/FP/return mismatch");
        // External mailbox producers may update the live context while these
        // pure operations run. Compare identical private snapshots, then write
        // only the operation's actual outputs to the live context once.
        g_spu_trampoline_fn = queued;
        _mm_setcsr(csr);
        commit(ctx, prepared);
        ++control.compared;
    } else commit(ctx, prepared);
    const auto completed = ++control.completed;
    if (completed == 1 || completed % 4096 == 0)
        report("[native-pcm] completed=%llu compared=%llu fallback=%llu\n",
            completed, control.compared.load(), control.fallback.load());
}
} // namespace

extern "C" void motorstorm_pcm_cubic(spu_context* ctx) {
    try { execute(ctx); }
    catch (const std::exception& error) {
        std::fprintf(stderr, "NATIVE_PCM_ERROR %s\n", error.what()); std::abort();
    }
}

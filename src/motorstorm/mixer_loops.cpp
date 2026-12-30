#include "mixer_loops.h"

#include <cstring>
#include <immintrin.h>
#include <initializer_list>

namespace motorstorm::game {
namespace {

// The arithmetic mode of the SPU: cut toward zero, small results are zero, small inputs count as
// zero. The mixer thread runs in this mode already. Then the two slow writes are not needed.
class SpuMode {
public:
    SpuMode() : saved_(_mm_getcsr()), held_((saved_ & bits) == bits) {
        if (!held_) _mm_setcsr(saved_ | bits);
    }
    ~SpuMode() {
        if (!held_) _mm_setcsr(saved_);
    }
    SpuMode(const SpuMode&) = delete;
    SpuMode& operator=(const SpuMode&) = delete;
private:
    static constexpr unsigned bits = 0xffc0; // rounding, both zero bits, no exception stops the program
    unsigned saved_;
    bool held_;
};

inline __m256i byte_order() {
    return _mm256_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12,
                            3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
}
inline __m256 load(const std::uint8_t* from) {
    return _mm256_castsi256_ps(_mm256_shuffle_epi8(
        _mm256_loadu_si256(reinterpret_cast<const __m256i*>(from)), byte_order()));
}
inline void store(std::uint8_t* to, __m256 value) {
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(to),
                        _mm256_shuffle_epi8(_mm256_castps_si256(value), byte_order()));
}
// The SPU has one zero. Adding +0 turns -0 into +0 and changes no other number.
inline __m256 one_zero(__m256 value) { return _mm256_add_ps(value, _mm256_setzero_ps()); }

inline __m256i magnitude(__m256 value) {
    return _mm256_and_si256(_mm256_castps_si256(value), _mm256_set1_epi32(0x7fffffff));
}
// True when one of the magnitudes has `limit` or more. The bits of floats have the order of the
// numbers. Infinity and "not a number" come after all of them.
inline bool reaches(__m256i magnitudes, std::uint32_t limit) {
    return _mm256_movemask_epi8(_mm256_cmpgt_epi32(
        magnitudes, _mm256_set1_epi32(static_cast<int>(limit - 1)))) != 0;
}
constexpr std::uint32_t two_to_31 = 0x4f000000, two_to_63 = 0x5f000000, two_to_127 = 0x7f000000;

// The passes of gain and of gain and add. A result of 2^127 or more ends them: from 2^128 on the
// SPU has other numbers. An input outside the range of x86 gives infinity or "not a number", so
// it ends them too.
template <class Operation>
inline std::uint32_t mix_passes(std::uint8_t* target, const std::uint8_t* source,
                                std::uint32_t passes, Operation operation) {
    for (std::uint32_t pass = 0; pass < passes; ++pass) {
        const __m256 r0 = one_zero(operation(source, target));
        const __m256 r1 = one_zero(operation(source + 32, target + 32));
        const __m256 r2 = one_zero(operation(source + 64, target + 64));
        const __m256 r3 = one_zero(operation(source + 96, target + 96));
        if (reaches(_mm256_max_epi32(_mm256_max_epi32(magnitude(r0), magnitude(r1)),
                                     _mm256_max_epi32(magnitude(r2), magnitude(r3))), two_to_127))
            return pass;
        store(target, r0);
        store(target + 32, r1);
        store(target + 64, r2);
        store(target + 96, r3);
        source += mixer_pass_bytes;
        target += mixer_pass_bytes;
    }
    return passes;
}

inline std::uint32_t gain_passes(std::uint8_t* target, const std::uint8_t* source, __m256 gain,
                                 std::uint32_t passes) {
    return mix_passes(target, source, passes, [gain](const std::uint8_t* from, const std::uint8_t*) {
        return _mm256_mul_ps(gain, load(from));
    });
}

inline bool below(float value, std::uint32_t limit) {
    std::uint32_t bits;
    std::memcpy(&bits, &value, 4);
    return (bits & 0x7fffffff) < limit;
}

} // namespace

std::uint32_t mix_gain_add(std::uint8_t* target, const std::uint8_t* source, const float* gain,
                           std::uint32_t passes) {
    const SpuMode mode;
    const __m256 gains = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(gain));
    return mix_passes(target, source, passes, [gains](const std::uint8_t* from, const std::uint8_t* to) {
        return _mm256_fmadd_ps(gains, load(from), load(to));
    });
}

std::uint32_t mix_gain(std::uint8_t* target, const std::uint8_t* source, const float* gain,
                       std::uint32_t passes) {
    const SpuMode mode;
    return gain_passes(target, source, _mm256_broadcast_ps(reinterpret_cast<const __m128*>(gain)), passes);
}

void mix_copy(std::uint8_t* target, const std::uint8_t* source, std::uint32_t passes) {
    for (; passes; --passes, target += mixer_pass_bytes, source += mixer_pass_bytes) {
        const auto* from = reinterpret_cast<const __m256i*>(source);
        const __m256i q0 = _mm256_loadu_si256(from), q1 = _mm256_loadu_si256(from + 1);
        const __m256i q2 = _mm256_loadu_si256(from + 2), q3 = _mm256_loadu_si256(from + 3);
        auto* to = reinterpret_cast<__m256i*>(target);
        _mm256_storeu_si256(to, q0);
        _mm256_storeu_si256(to + 1, q1);
        _mm256_storeu_si256(to + 2, q2);
        _mm256_storeu_si256(to + 3, q3);
    }
}

void mix_fill(std::uint8_t* target, const std::uint8_t* value, std::uint32_t passes) {
    const __m256i fill = _mm256_broadcastsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(value)));
    for (; passes; --passes, target += mixer_pass_bytes) {
        auto* to = reinterpret_cast<__m256i*>(target);
        _mm256_storeu_si256(to, fill);
        _mm256_storeu_si256(to + 1, fill);
        _mm256_storeu_si256(to + 2, fill);
        _mm256_storeu_si256(to + 3, fill);
    }
}

std::uint32_t mix_envelope(std::uint8_t* samples, const std::uint8_t* gains, std::uint32_t passes) {
    const SpuMode mode;
    std::uint32_t pass = 0;
    while (pass < passes) {
        const std::uint32_t which = pass / envelope_gain_passes % envelope_gains;
        std::int32_t bits;
        std::memcpy(&bits, gains + 4 * which, 4);
        const __m256 gain = _mm256_castsi256_ps(_mm256_shuffle_epi8(_mm256_set1_epi32(bits), byte_order()));
        const std::uint32_t left = passes - pass;
        const std::uint32_t run = left < envelope_gain_passes ? left : envelope_gain_passes;
        std::uint8_t* const at = samples + pass * mixer_pass_bytes;
        const std::uint32_t done = gain_passes(at, at, gain, run);
        pass += done;
        if (done < run) break;
    }
    return pass;
}

std::uint32_t mix_filter(std::uint8_t* target, const std::uint8_t* source, FilterState& state,
                         std::uint32_t passes) {
    if (passes > filter_most_passes) passes = filter_most_passes;
    // With factors below 2^31 and samples below 2^63 each of the five products is below 2^94, so
    // no sum on the way comes near 2^127. The test below then only has to look at the samples.
    for (const float factor : {state.b0, state.b1, state.b2, state.a1, state.a2})
        if (!below(factor, two_to_31)) return 0;
    for (const float sample : {state.x1, state.x2, state.y1, state.y2})
        if (!below(sample, two_to_63)) return 0;
    const SpuMode mode;
    constexpr std::uint32_t pass_samples = filter_pass_bytes / 4;
    constexpr std::uint32_t most = filter_most_passes * pass_samples;
    const std::uint32_t samples = passes * pass_samples;
    // Inputs and outputs with the two before them, and the part of each output that the inputs give.
    alignas(32) float in[2 + most], out[2 + most], part[most];
    in[0] = state.x2;
    in[1] = state.x1;
    out[0] = state.y2;
    out[1] = state.y1;
    for (std::uint32_t i = 0; i < samples; i += pass_samples)
        _mm256_storeu_ps(in + 2 + i, load(source + 4 * i));
    const __m256 b0 = _mm256_set1_ps(state.b0), b1 = _mm256_set1_ps(state.b1), b2 = _mm256_set1_ps(state.b2);
    for (std::uint32_t i = 0; i < samples; i += pass_samples)
        _mm256_store_ps(part + i, _mm256_fmadd_ps(_mm256_loadu_ps(in + i), b2,
            _mm256_fmadd_ps(_mm256_loadu_ps(in + 1 + i), b1, _mm256_mul_ps(b0, _mm256_loadu_ps(in + 2 + i)))));
    // Each output needs the two before it, so this part goes one sample at a time.
    const __m128 a1 = _mm_set_ss(state.a1), a2 = _mm_set_ss(state.a2);
    __m128 y1 = _mm_set_ss(state.y1), y2 = _mm_set_ss(state.y2);
    for (std::uint32_t i = 0; i < samples; i += 2) {
        y2 = _mm_fmadd_ss(y2, a2, _mm_fmadd_ss(y1, a1, _mm_load_ss(part + i)));
        _mm_store_ss(out + 2 + i, y2);
        y1 = _mm_fmadd_ss(y1, a2, _mm_fmadd_ss(y2, a1, _mm_load_ss(part + 1 + i)));
        _mm_store_ss(out + 3 + i, y1);
    }
    std::uint32_t pass = 0;
    for (; pass < passes; ++pass) {
        const std::uint32_t i = pass * pass_samples;
        const __m256 result = one_zero(_mm256_loadu_ps(out + 2 + i));
        if (reaches(_mm256_max_epi32(magnitude(result), magnitude(_mm256_loadu_ps(in + 2 + i))), two_to_63))
            break;
        store(target + 4 * i, result);
    }
    if (pass) {
        const std::uint32_t next = pass * pass_samples;
        state.x1 = in[next + 1];
        state.x2 = in[next];
        const __m128 zero = _mm_setzero_ps();
        _mm_store_ss(&state.y1, _mm_add_ss(_mm_load_ss(out + next + 1), zero));
        _mm_store_ss(&state.y2, _mm_add_ss(_mm_load_ss(out + next), zero));
    }
    return pass;
}

} // namespace motorstorm::game

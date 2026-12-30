#include "pcm_cubic.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <immintrin.h>
#include <stdexcept>

namespace motorstorm::game {
namespace {

class AudioFpScope {
public:
    AudioFpScope() : saved_(_mm_getcsr()) {
        _mm_setcsr((saved_ & ~0x603fu) | 0x6000u | 0x8040u | 0x1f80u);
    }
    ~AudioFpScope() { _mm_setcsr(saved_); }
    AudioFpScope(const AudioFpScope&) = delete;
    AudioFpScope& operator=(const AudioFpScope&) = delete;
private:
    unsigned saved_;
};

// The guest has one zero, and x86 can leave -0 in its place. The sign of a zero
// changes no result that is not a zero itself: here are only sums and products.
// So it is removed where a value leaves the resampler, not after each operation.
// In this mode x + 0 is +0 for both zeros and x for every other number.
__m128 canonical(__m128 value) { return _mm_add_ps(value, _mm_setzero_ps()); }
__m128 add(__m128 a, __m128 b) { return _mm_add_ps(a, b); }
__m128 sub(__m128 a, __m128 b) { return _mm_sub_ps(a, b); }
__m128 mul(__m128 a, __m128 b) { return _mm_mul_ps(a, b); }
__m128 fused(__m128 a, __m128 b, __m128 c) { return _mm_fmadd_ps(a, b, c); }

bool overlaps(const void* a, std::size_t an, const void* b, std::size_t bn) {
    if (!an || !bn) return false;
    const auto av = reinterpret_cast<std::uintptr_t>(a);
    const auto bv = reinterpret_cast<std::uintptr_t>(b);
    return av <= bv ? bv - av < an : av - bv < bn;
}

void advance(PcmCubicState& state) {
    const auto step = _mm_loadu_ps(state.advance.data());
    auto position = _mm_loadu_ps(state.positions.data() + 12);
    for (unsigned group = 0; group < 4; ++group) {
        position = add(position, step);
        _mm_storeu_ps(state.positions.data() + group * 4, canonical(position));
    }
}

bool negative(float value) {
    const auto bits = std::bit_cast<std::uint32_t>(value);
    return (bits >> 31) && (bits & 0x7fffffffu);
}

// The size of a number in whole samples: rounded down, and up if it has a
// fraction. Whole-number arithmetic: the float mode of the caller stays unused.
struct Extent {
    bool known;
    std::uint32_t down, up;
};
Extent extent(float value) {
    const auto bits = std::bit_cast<std::uint32_t>(value) & 0x7fffffffu;
    const auto exponent = bits >> 23;
    if (exponent > 150) return {false, 0, 0};
    // The mode of the resampler takes numbers below 2^-126 as zero.
    if (exponent < 127) return {true, 0, exponent ? 1u : 0u};
    const auto digits = (bits & 0x7fffffu) | 0x800000u, shift = 150 - exponent;
    const auto down = digits >> shift;
    return {true, down, down + ((down << shift) != digits)};
}

__m128 interpolate(std::span<const std::int16_t> samples, __m128 position) {
    alignas(16) std::int32_t indices[4];
    _mm_store_si128(reinterpret_cast<__m128i*>(indices), _mm_cvttps_epi32(position));
    alignas(16) float points[4][4];
    for (unsigned point = 0; point < 4; ++point) {
        for (unsigned lane = 0; lane < 4; ++lane) {
            points[point][lane] = static_cast<float>(samples[indices[lane] + point]) * 0x1p-15f;
        }
    }
    const auto x0 = _mm_load_ps(points[0]), x1 = _mm_load_ps(points[1]);
    const auto x2 = _mm_load_ps(points[2]), x3 = _mm_load_ps(points[3]);
    const auto t = sub(position, _mm_cvtepi32_ps(_mm_load_si128(
        reinterpret_cast<const __m128i*>(indices))));
    const auto half = _mm_set1_ps(0.5f);
    const auto u = mul(sub(x2, x0), half);
    const auto v = sub(x1, x2), w = sub(x3, x1);
    const auto h = add(u, v), j = add(v, h);
    const auto k = fused(w, half, j), l = add(h, k);
    const auto negative_l = _mm_xor_ps(l, _mm_set1_ps(-0.0f));
    const auto m = fused(t, k, negative_l);
    const auto n = fused(t, m, u);
    return canonical(fused(t, n, x1));
}

} // namespace

std::uint64_t pcm_cubic_window(const PcmCubicState& state, std::size_t blocks) {
    std::uint64_t first = 0, step = 0;
    bool back = false;
    for (float position : state.positions) {
        const auto size = extent(position);
        if (!size.known || negative(position)) return 0;
        first = std::max<std::uint64_t>(first, size.down);
    }
    for (float value : state.advance) {
        const auto size = extent(value);
        if (!size.known) return 0;
        if (negative(value)) back = true;
        else step = std::max<std::uint64_t>(step, size.up);
    }
    // The first block starts at the given positions. Each later block has four
    // groups, one step apart.
    const std::uint64_t later = blocks ? blocks - 1 : 0;
    if (back) {
        AudioFpScope fp;
        auto last = state;
        for (std::uint64_t block = 0; block < later; ++block) advance(last);
        for (float position : last.positions) if (negative(position)) return 0;
    }
    return first + later * 4 * step + 4;
}

void resample_pcm16_cubic(std::span<const std::int16_t> samples,
                         PcmCubicState& state, std::span<float> output) {
    if (samples.size() > (1u << 24) || output.size() % 16 ||
        overlaps(samples.data(), samples.size_bytes(), output.data(), output.size_bytes()) ||
        overlaps(&state, sizeof(state), samples.data(), samples.size_bytes()) ||
        overlaps(&state, sizeof(state), output.data(), output.size_bytes())) {
        throw std::invalid_argument("Invalid PCM cubic storage");
    }
    const auto window = pcm_cubic_window(state, output.size() / 16);
    if (!window || window > samples.size())
        throw std::invalid_argument("PCM cubic position outside source");
    AudioFpScope fp;
    for (std::size_t block = 0; block < output.size(); block += 16) {
        for (unsigned group = 0; group < 4; ++group) {
            _mm_storeu_ps(output.data() + block + group * 4,
                         interpolate(samples, _mm_loadu_ps(state.positions.data() + group * 4)));
        }
        advance(state);
    }
}

} // namespace motorstorm::game

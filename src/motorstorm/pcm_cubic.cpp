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

bool overlaps(const void* a, std::size_t an, const void* b, std::size_t bn) {
    if (!an || !bn) return false;
    const auto av = reinterpret_cast<std::uintptr_t>(a);
    const auto bv = reinterpret_cast<std::uintptr_t>(b);
    return av <= bv ? bv - av < an : av - bv < bn;
}

// The guest has one zero, and x86 can leave -0 in its place. The sign of a zero
// changes no result that is not a zero itself: here are only sums and products.
// So it is removed where a value leaves the resampler, not after each operation.
// In this mode x + 0 is +0 for both zeros and x for every other number.
__m256 canonical(__m256 value) { return _mm256_add_ps(value, _mm256_setzero_ps()); }

// The positions of one block. The next block starts one step after the last group.
struct Block {
    __m128 group[4];
    explicit Block(const PcmCubicState& state) {
        for (unsigned i = 0; i < 4; ++i) group[i] = _mm_loadu_ps(state.positions.data() + i * 4);
    }
    void advance(__m128 step) {
        group[0] = _mm_add_ps(group[3], step);
        for (unsigned i = 1; i < 4; ++i) group[i] = _mm_add_ps(group[i - 1], step);
    }
    __m256 low() const { return _mm256_insertf128_ps(_mm256_castps128_ps256(group[0]), group[1], 1); }
    __m256 high() const { return _mm256_insertf128_ps(_mm256_castps128_ps256(group[2]), group[3], 1); }
    void store(PcmCubicState& state) const {
        _mm256_storeu_ps(state.positions.data(), canonical(low()));
        _mm256_storeu_ps(state.positions.data() + 8, canonical(high()));
    }
};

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

// A pair of 16-bit factors for _mm256_madd_epi16.
__m256i factors(int first, int second) {
    return _mm256_set1_epi32(static_cast<int>((first & 0xffff) | static_cast<unsigned>(second) << 16));
}

// Eight output samples. With t as the fraction of a position and a, b, c, d as
// its four source samples, the routine of the guest makes
//   u = (c - a) / 2,  h = u + (b - c),  k = (d - b) / 2 + ((b - c) + h),  l = h + k
//   ((t * k - l) * t + u) * t + b      each product and its sum rounded once.
// The samples have 16 bits, so u, k and l are exact. Twice their value is a sum
// of whole numbers: 2u = c - a, 2k = -a + 3b - 3c + d, 2l = -2a + 5b - 4c + d.
__m256 interpolate(const std::uint8_t* samples, __m256 position) {
    const auto whole = _mm256_cvttps_epi32(position);
    const auto t = _mm256_sub_ps(position, _mm256_cvtepi32_ps(whole));

    // The indices go through memory, and volatile keeps the compiler from taking
    // them out of the vector one by one: that needs the two execution units which
    // the shuffles below need.
    alignas(32) std::uint32_t stored[8];
    _mm256_store_si256(reinterpret_cast<__m256i*>(stored), whole);
    const volatile std::uint32_t* const index = stored;
    // One load brings the four samples of a position.
    const auto at = [&](unsigned i) {
        return reinterpret_cast<const double*>(samples + 2 * static_cast<std::size_t>(index[i]));
    };
    const auto two = [&](unsigned i) {
        const auto first = _mm_loadl_pd(_mm_setzero_pd(), at(i));
        return _mm_loadh_pd(first, at(i + 1));
    };
    const auto pairs = [&](unsigned i) {
        const auto low = _mm256_castpd128_pd256(two(i));
        return _mm256_castpd_si256(_mm256_insertf128_pd(low, two(i + 4), 1));
    };
    auto even = pairs(0), odd = pairs(2);

    // The low byte first, and the pairs (a, b) and (c, d) of two positions side
    // by side: in even the pairs (a, b) come first, in odd the pairs (c, d).
    even = _mm256_shuffle_epi8(even, _mm256_setr_epi8(
        1, 0, 3, 2, 9, 8, 11, 10, 5, 4, 7, 6, 13, 12, 15, 14,
        1, 0, 3, 2, 9, 8, 11, 10, 5, 4, 7, 6, 13, 12, 15, 14));
    odd = _mm256_shuffle_epi8(odd, _mm256_setr_epi8(
        5, 4, 7, 6, 13, 12, 15, 14, 1, 0, 3, 2, 9, 8, 11, 10,
        5, 4, 7, 6, 13, 12, 15, 14, 1, 0, 3, 2, 9, 8, 11, 10));
    const auto ab = _mm256_blend_epi32(even, odd, 0xcc);
    const auto cd = _mm256_shuffle_epi32(_mm256_blend_epi32(even, odd, 0x33), 0x4e);

    const auto sum = [&](int a, int b, int c, int d) {
        return _mm256_add_epi32(_mm256_madd_epi16(ab, factors(a, b)), _mm256_madd_epi16(cd, factors(c, d)));
    };
    // A sample is n / 2^15. The scale comes before the three products and not
    // after them: a product below 2^-126 is zero, and it must be the same product.
    const auto real = [](__m256i n, float scale) {
        return _mm256_mul_ps(_mm256_cvtepi32_ps(n), _mm256_set1_ps(scale));
    };
    const auto k = real(sum(-1, 3, -3, 1), 0x1p-16f);
    const auto l = real(sum(-2, 5, -4, 1), 0x1p-16f);
    const auto u = real(sum(-1, 0, 1, 0), 0x1p-16f);
    const auto b = real(_mm256_srai_epi32(ab, 16), 0x1p-15f);
    const auto cubic = _mm256_fmsub_ps(t, k, l);
    const auto square = _mm256_fmadd_ps(t, cubic, u);
    return canonical(_mm256_fmadd_ps(t, square, b));
}

void store_big_endian(std::uint8_t* output, __m256 value) {
    const auto order = _mm256_setr_epi8(
        3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12,
        3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(output),
                        _mm256_shuffle_epi8(_mm256_castps_si256(value), order));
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
        const auto by = _mm_loadu_ps(state.advance.data());
        Block block(state);
        for (std::uint64_t i = 0; i < later; ++i) block.advance(by);
        PcmCubicState last;
        block.store(last);
        for (float position : last.positions) if (negative(position)) return 0;
    }
    return first + later * 4 * step + 4;
}

void resample_pcm16_cubic(std::span<const std::uint8_t> samples,
                         PcmCubicState& state, std::span<std::uint8_t> output) {
    if (samples.size() > (2u << 24) || output.size() % 64 ||
        overlaps(samples.data(), samples.size(), output.data(), output.size()) ||
        overlaps(&state, sizeof(state), samples.data(), samples.size()) ||
        overlaps(&state, sizeof(state), output.data(), output.size())) {
        throw std::invalid_argument("Invalid PCM cubic storage");
    }
    const auto window = pcm_cubic_window(state, output.size() / 64);
    if (!window || window > samples.size() / 2)
        throw std::invalid_argument("PCM cubic position outside source");
    if (output.empty()) return;
    AudioFpScope fp;
    const auto step = _mm_loadu_ps(state.advance.data());
    const auto* const source = samples.data();
    auto* target = output.data();
    const auto* const end = target + output.size();
    Block block(state);
    for (; target != end; target += 64) {
        store_big_endian(target, interpolate(source, block.low()));
        store_big_endian(target + 32, interpolate(source, block.high()));
        block.advance(step);
    }
    block.store(state);
}

} // namespace motorstorm::game

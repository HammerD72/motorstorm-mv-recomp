#include "mixer_transform.h"

#include <cstring>
#include <immintrin.h>

#if defined(_MSC_VER)
#define MIXER_NOINLINE __declspec(noinline)
#else
#define MIXER_NOINLINE __attribute__((noinline))
#endif

namespace motorstorm::game {
namespace {

using Vector = __m256;

// Rounding toward zero, denormals are zero for operands and results, no
// exceptions: the mode of the SPU. The mixer thread is in it most of the time.
// The arithmetic is in functions that are not inlined, so that the compiler
// cannot move it out of the mode.
class SpuMode {
public:
    SpuMode() : saved_(_mm_getcsr()), change_((saved_ & kMode) != kMode) {
        if (change_) _mm_setcsr(saved_ | kMode);
    }
    ~SpuMode() {
        if (change_) _mm_setcsr(saved_);
    }
    SpuMode(const SpuMode&) = delete;
    SpuMode& operator=(const SpuMode&) = delete;

private:
    static constexpr unsigned kMode = 0xffc0;
    unsigned saved_;
    bool change_;
};

constexpr unsigned kPoints = 1024, kQuarter = 256;

// The same work for the four quarters of an array. Written out like this, the
// compiler keeps the results of a pass in registers.
template <class Work>
inline void for_quarters(Work work) {
    work(0u);
    work(1u);
    work(2u);
    work(3u);
}

inline Vector add(Vector a, Vector b) { return _mm256_add_ps(a, b); }
inline Vector subtract(Vector a, Vector b) { return _mm256_sub_ps(a, b); }
inline Vector multiply(Vector a, Vector b) { return _mm256_mul_ps(a, b); }

// The host keeps the sign of a zero. Adding +0 removes it and changes no other value.
inline Vector positive_zero(Vector a) { return add(a, _mm256_setzero_ps()); }

inline Vector swap_bytes(Vector a) {
    const __m256i order = _mm256_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12,
                                           3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
    return _mm256_castsi256_ps(_mm256_shuffle_epi8(_mm256_castps_si256(a), order));
}
inline Vector load(const float* values) { return _mm256_load_ps(values); }
inline void store(float* values, Vector a) { _mm256_store_ps(values, a); }
inline Vector load_guest(const std::uint8_t* bytes) {
    return swap_bytes(_mm256_loadu_ps(reinterpret_cast<const float*>(bytes)));
}
inline void store_bytes(std::uint8_t* bytes, Vector a) {
    _mm256_storeu_ps(reinterpret_cast<float*>(bytes), a);
}

inline __m256i magnitude(Vector a) {
    return _mm256_and_si256(_mm256_castps_si256(a), _mm256_set1_epi32(0x7fffffff));
}
// Up to 2^127 the host and the SPU give the same results. With all input values
// below 2^63 and with the limits of read_mixer_tables no step goes beyond 2^115:
// the window makes a value at most 2 times as large, each of the first four
// stages 16 times, the last stage 4 times and the division 2^44 times. The
// division comes after the scale of 1/1024.
inline bool too_large(__m256i largest) {
    return _mm256_movemask_epi8(_mm256_cmpgt_epi32(largest, _mm256_set1_epi32(0x5effffff))) != 0;
}

// True when all values are zero. A denormal is a zero for the SPU.
bool silent(const std::uint8_t* bytes, unsigned size) {
    const __m256i exponent = _mm256_set1_epi32(0x0000807f); // big endian
    const auto* values = reinterpret_cast<const __m256i*>(bytes);
    for (unsigned i = 0; i < size / 32; i += 4) {
        const __m256i any = _mm256_or_si256(
            _mm256_or_si256(_mm256_loadu_si256(values + i), _mm256_loadu_si256(values + i + 1)),
            _mm256_or_si256(_mm256_loadu_si256(values + i + 2), _mm256_loadu_si256(values + i + 3)));
        if (!_mm256_testz_si256(any, exponent)) return false;
    }
    return true;
}

// Sums and differences of four rows: 0 with 2 and 1 with 3.
struct Halves {
    Vector even_sum, odd_sum, even_difference, odd_difference;
};
inline Halves halves(Vector row0, Vector row1, Vector row2, Vector row3) {
    return {add(row0, row2), add(row1, row3), subtract(row0, row2), subtract(row1, row3)};
}

// Four results for the two arrays of the program, a and b.
struct Rows {
    Vector a[4], b[4];
};
inline Rows butterfly(const Halves& a, const Halves& b) {
    return {{add(a.even_sum, a.odd_sum), subtract(a.even_sum, a.odd_sum),
             add(a.even_difference, b.odd_difference), subtract(a.even_difference, b.odd_difference)},
            {add(b.even_sum, b.odd_sum), subtract(b.even_sum, b.odd_sum),
             subtract(b.even_difference, a.odd_difference), add(b.even_difference, a.odd_difference)}};
}

// Turns the results 1 to 3 by the factors of the stage. One product of each sum
// is rounded before the sum, the other is not. Which one it is follows the program:
// b[2] is the exception.
template <unsigned Size>
inline void turn(Rows& r, const float (&factor)[6][Size], unsigned i) {
    const Vector a1 = r.a[1], b1 = r.b[1], a2 = r.a[2], b2 = r.b[2], a3 = r.a[3], b3 = r.b[3];
    r.a[1] = _mm256_fmsub_ps(a1, load(factor[2] + i), multiply(b1, load(factor[3] + i)));
    r.b[1] = _mm256_fmadd_ps(b1, load(factor[2] + i), multiply(a1, load(factor[3] + i)));
    r.a[2] = _mm256_fmsub_ps(a2, load(factor[0] + i), multiply(b2, load(factor[1] + i)));
    r.b[2] = _mm256_fmadd_ps(a2, load(factor[1] + i), multiply(b2, load(factor[0] + i)));
    r.a[3] = _mm256_fmsub_ps(a3, load(factor[4] + i), multiply(b3, load(factor[5] + i)));
    r.b[3] = _mm256_fmadd_ps(b3, load(factor[4] + i), multiply(a3, load(factor[5] + i)));
}

struct Arrays {
    alignas(32) float a[kPoints], b[kPoints];
};

inline void store_rows(Arrays& x, const Rows& r, unsigned place, unsigned distance) {
    for_quarters([&](unsigned row) {
        store(x.a + place + row * distance, r.a[row]);
        store(x.b + place + row * distance, r.b[row]);
    });
}

// The second and the third stage: groups of four rows, each `Size` values long.
template <unsigned Size>
inline void stage(Arrays& x, const float (&factor)[6][Size]) {
    for (unsigned group = 0; group < kPoints; group += 4 * Size) {
        for (unsigned i = 0; i < Size; i += 8) {
            const float *a = x.a + group + i, *b = x.b + group + i;
            Rows r = butterfly(halves(load(a), load(a + Size), load(a + 2 * Size), load(a + 3 * Size)),
                               halves(load(b), load(b + Size), load(b + 2 * Size), load(b + 3 * Size)));
            turn(r, factor, i);
            store_rows(x, r, group + i, Size);
        }
    }
}

// In the fourth stage a row has four values, half a register. The two halves of
// a register work on two groups that are 128 values apart. So the results have
// column n and column n + 32 of a quarter in one register. The exchange makes
// two neighbouring columns from them.
constexpr unsigned kOtherGroup = 128;
constexpr unsigned place_of_row(unsigned row) { return 8 * (row & 1) + kOtherGroup * (row >> 1); }
constexpr unsigned place_of_column(unsigned column) {
    return 16 * ((column >> 2) & 7) + place_of_row(column & 3) + 4 * (column >> 5);
}
inline Halves halves_of_groups(const float* values) {
    const Vector rows01 = load(values), rows23 = load(values + 8);
    const Vector other01 = load(values + kOtherGroup), other23 = load(values + kOtherGroup + 8);
    return halves(_mm256_permute2f128_ps(rows01, other01, 0x20), _mm256_permute2f128_ps(rows01, other01, 0x31),
                  _mm256_permute2f128_ps(rows23, other23, 0x20), _mm256_permute2f128_ps(rows23, other23, 0x31));
}

void middle_stages(const MixerTables& tables, Arrays& x, MixerLastPair& last) {
    stage(x, tables.second);
    stage(x, tables.third);
    for (unsigned quarter = 0; quarter < kPoints; quarter += kQuarter) {
        for (unsigned group = quarter; group < quarter + kOtherGroup; group += 16) {
            Rows r = butterfly(halves_of_groups(x.a + group), halves_of_groups(x.b + group));
            turn(r, tables.fourth, 0);
            for_quarters([&](unsigned row) {
                store(x.a + group + place_of_row(row), r.a[row]);
                store(x.b + group + place_of_row(row), r.b[row]);
            });
        }
    }
    const __m128 zero = _mm_setzero_ps();
    for (unsigned side = 0; side < 2; ++side) {
        for (unsigned quarter = 0; quarter < 4; ++quarter) {
            const unsigned place = tables.last_pair[side] + quarter * kQuarter;
            _mm_store_ps(last.value[side][0][quarter], _mm_add_ps(_mm_load_ps(x.a + place), zero));
            _mm_store_ps(last.value[side][1][quarter], _mm_add_ps(_mm_load_ps(x.b + place), zero));
        }
    }
}

// Reads two columns. The exchange also turns the 4 x 4 values of a column: value
// k of the four quarters becomes a row.
inline Halves halves_of_columns(const float* values) {
    const Vector q0 = load(values), q1 = load(values + kQuarter);
    const Vector q2 = load(values + 2 * kQuarter), q3 = load(values + 3 * kQuarter);
    const Vector low02 = _mm256_unpacklo_ps(q0, q2), low13 = _mm256_unpacklo_ps(q1, q3);
    const Vector high02 = _mm256_unpackhi_ps(q0, q2), high13 = _mm256_unpackhi_ps(q1, q3);
    return halves(_mm256_shuffle_ps(low02, low13, 0x44), _mm256_shuffle_ps(low02, low13, 0xee),
                  _mm256_shuffle_ps(high02, high13, 0x44), _mm256_shuffle_ps(high02, high13, 0xee));
}

// The exchange of the columns and the last stage. `finish` gets a column number
// and the results of this column and the next one, one row for each quarter.
template <class Finish>
inline void last_stage(const MixerTables& tables, const Arrays& x, Finish finish) {
    for (unsigned column = 0; column < 64; column += 2) {
        const unsigned place = tables.source[column / 2];
        const Rows r = butterfly(halves_of_columns(x.a + place), halves_of_columns(x.b + place));
        finish(column, Rows{{r.a[0], r.a[2], r.a[1], r.a[3]}, {r.b[0], r.b[2], r.b[1], r.b[3]}});
    }
}

constexpr unsigned kQuarterBytes = kQuarter * 4;

template <bool Windowed>
MIXER_NOINLINE bool forward(const MixerTables& tables, std::uint8_t* input, std::uint8_t* output,
                            std::uint8_t* work, MixerLastPair& last) {
    Arrays x;
    __m256i largest = _mm256_setzero_si256();
    // The first stage. The imaginary parts are zero, so half of its work is left out.
    for (unsigned i = 0; i < kQuarter; i += 8) {
        Vector row[4];
        for_quarters([&](unsigned q) {
            row[q] = load_guest(input + 4 * i + q * kQuarterBytes);
            largest = _mm256_max_epi32(largest, magnitude(row[q]));
            if constexpr (Windowed) row[q] = multiply(row[q], load(tables.window + i + q * kQuarter));
        });
        const Halves h = halves(row[0], row[1], row[2], row[3]);
        const auto factor = [&](unsigned n) { return load(tables.first[n] + i); };
        const Vector difference = subtract(h.even_sum, h.odd_sum);
        store(x.a + i, add(h.even_sum, h.odd_sum));
        store(x.b + i, _mm256_setzero_ps());
        store(x.a + i + kQuarter, multiply(difference, factor(2)));
        store(x.b + i + kQuarter, multiply(difference, factor(3)));
        store(x.a + i + 2 * kQuarter,
              _mm256_fmadd_ps(h.even_difference, factor(0), multiply(h.odd_difference, factor(1))));
        store(x.b + i + 2 * kQuarter,
              _mm256_fmsub_ps(h.even_difference, factor(1), multiply(h.odd_difference, factor(0))));
        store(x.a + i + 3 * kQuarter,
              _mm256_fmsub_ps(h.even_difference, factor(4), multiply(h.odd_difference, factor(5))));
        store(x.b + i + 3 * kQuarter,
              _mm256_fmadd_ps(h.odd_difference, factor(4), multiply(h.even_difference, factor(5))));
    }
    if (too_large(largest)) return false;
    middle_stages(tables, x, last);
    last_stage(tables, x, [&](unsigned column, const Rows& r) {
        for_quarters([&](unsigned q) {
            const Vector real = swap_bytes(positive_zero(r.a[q])), imaginary = swap_bytes(positive_zero(r.b[q]));
            store_bytes(input + 16 * column + q * kQuarterBytes, real);
            store_bytes(work + 16 * column + q * kQuarterBytes, imaginary);
            if (q >= 2) return;
            const Vector low = _mm256_unpacklo_ps(real, imaginary), high = _mm256_unpackhi_ps(real, imaginary);
            std::uint8_t* const place = output + 32 * column + 2 * q * kQuarterBytes;
            store_bytes(place, _mm256_permute2f128_ps(low, high, 0x20));
            store_bytes(place + 32, _mm256_permute2f128_ps(low, high, 0x31));
        });
    });
    return true;
}

// The first stage of the inverse transform. The second half of the spectrum is
// the mirror of the first with the other sign in the imaginary parts. The program
// uses value 511 in the place of value 512, which the input does not have.
// The program exchanges its arrays for the way back: a gets the imaginary parts.
inline bool first_stage_inverse(const MixerTables& tables, const std::uint8_t* input, Arrays& x) {
    alignas(32) float real[520], imaginary[520];
    __m256i largest = _mm256_setzero_si256();
    for (unsigned i = 0; i < 512; i += 8) {
        const Vector v0 = load_guest(input + 8 * i), v1 = load_guest(input + 8 * i + 32);
        largest = _mm256_max_epi32(largest, _mm256_max_epi32(magnitude(v0), magnitude(v1)));
        const Vector low = _mm256_permute2f128_ps(v0, v1, 0x20), high = _mm256_permute2f128_ps(v0, v1, 0x31);
        store(real + i, _mm256_shuffle_ps(low, high, 0x88));
        store(imaginary + i, _mm256_shuffle_ps(low, high, 0xdd));
    }
    if (too_large(largest)) return false;
    real[512] = real[511];
    imaginary[512] = imaginary[511];
    const auto mirror = [](const float* values) {
        return _mm256_permutevar8x32_ps(_mm256_loadu_ps(values), _mm256_setr_epi32(7, 6, 5, 4, 3, 2, 1, 0));
    };
    for (unsigned i = 0; i < kQuarter; i += 8) {
        const Vector i0 = load(imaginary + i), i1 = load(imaginary + kQuarter + i);
        const Vector i2 = mirror(imaginary + 505 - i), i3 = mirror(imaginary + 249 - i);
        // i2 and i3 have the other sign: a sum becomes a difference.
        const Halves a{subtract(i0, i2), subtract(i1, i3), add(i0, i2), add(i1, i3)};
        Rows r = butterfly(a, halves(load(real + i), load(real + kQuarter + i),
                                     mirror(real + 505 - i), mirror(real + 249 - i)));
        turn(r, tables.first, i);
        store_rows(x, r, i, kQuarter);
    }
    return true;
}

constexpr float kScale = 0x1p-10f; // 1 / 1024

// Stores the rows of two columns in the work arrays and returns the bytes of the real parts.
inline void store_work(std::uint8_t* work, unsigned column, const Rows& r, Vector (&real)[4]) {
    for_quarters([&](unsigned q) {
        real[q] = swap_bytes(positive_zero(r.b[q]));
        store_bytes(work + 16 * column + q * kQuarterBytes, real[q]);
        store_bytes(work + 4096 + 16 * column + q * kQuarterBytes, swap_bytes(positive_zero(r.a[q])));
    });
}

inline Vector add_overlap(Vector value, const std::uint8_t* overlap) {
    return positive_zero(multiply(add(value, load_guest(overlap)), _mm256_set1_ps(kScale)));
}

MIXER_NOINLINE bool inverse_overlap(const MixerTables& tables, const std::uint8_t* input, std::uint8_t* output,
                                    std::uint8_t* work, std::uint8_t* overlap, MixerLastPair& last) {
    __m256i largest = _mm256_setzero_si256();
    for (unsigned i = 0; i < 2048; i += 32) largest = _mm256_max_epi32(largest, magnitude(load_guest(overlap + i)));
    Arrays x;
    if (too_large(largest) || !first_stage_inverse(tables, input, x)) return false;
    middle_stages(tables, x, last);
    last_stage(tables, x, [&](unsigned column, const Rows& r) {
        Vector real[4];
        store_work(work, column, r, real);
        for_quarters([&](unsigned q) {
            if (q >= 2) return;
            const unsigned place = 16 * column + q * kQuarterBytes;
            store_bytes(output + place, swap_bytes(add_overlap(r.b[q], overlap + place)));
            store_bytes(overlap + place, real[q + 2]);
        });
    });
    return true;
}

MIXER_NOINLINE bool inverse_window(const MixerTables& tables, const std::uint8_t* input, std::uint8_t* output,
                                   std::uint8_t* work, MixerLastPair& last) {
    Arrays x;
    if (!first_stage_inverse(tables, input, x)) return false;
    middle_stages(tables, x, last);
    last_stage(tables, x, [&](unsigned column, const Rows& r) {
        Vector real[4];
        store_work(work, column, r, real);
        for_quarters([&](unsigned q) {
            // The division of the SPU: the product with the estimate, then one correction.
            const Vector window = load(tables.window + 4 * column + q * kQuarter);
            const Vector reciprocal = load(tables.reciprocal + 4 * column + q * kQuarter);
            const Vector value = multiply(r.b[q], _mm256_set1_ps(kScale));
            const Vector quotient = multiply(value, reciprocal);
            const Vector rest = _mm256_fnmadd_ps(quotient, window, value);
            store_bytes(output + 16 * column + q * kQuarterBytes,
                        swap_bytes(positive_zero(_mm256_fmadd_ps(rest, reciprocal, quotient))));
        });
    });
    return true;
}

// What inverse_overlap does when all results are zero.
MIXER_NOINLINE bool silent_overlap(std::uint8_t* output, std::uint8_t* overlap) {
    __m256i largest = _mm256_setzero_si256();
    for (unsigned i = 0; i < 2048; i += 32) largest = _mm256_max_epi32(largest, magnitude(load_guest(overlap + i)));
    if (too_large(largest)) return false;
    for (unsigned i = 0; i < 2048; i += 32)
        store_bytes(output + i, swap_bytes(add_overlap(_mm256_setzero_ps(), overlap + i)));
    std::memset(overlap, 0, 2048);
    return true;
}

std::uint32_t read_word(const std::uint8_t* bytes) {
    return std::uint32_t(bytes[0]) << 24 | std::uint32_t(bytes[1]) << 16 |
           std::uint32_t(bytes[2]) << 8 | std::uint32_t(bytes[3]);
}

// Copies floats into host byte order. False when a magnitude is outside of least to most.
bool read_values(const std::uint8_t* bytes, float* values, unsigned count, std::uint32_t least, std::uint32_t most) {
    bool good = true;
    for (unsigned i = 0; i < count; ++i) {
        const std::uint32_t bits = read_word(bytes + 4 * i);
        good = good && (bits & 0x7fffffffu) >= least && (bits & 0x7fffffffu) <= most;
        std::memcpy(values + i, &bits, 4);
    }
    return good;
}

// The limits of the tables: 2 for the factors and the window, 2^-20 for the smallest window
// value, and 2^21 for a reciprocal. The tables of the program are far inside of them.
constexpr std::uint32_t kTwo = 0x40000000u, kSmall = 0x35800000u, kLarge = 0x4a000000u;

} // namespace

bool read_mixer_tables(const std::uint8_t* local_store, const float* reciprocal, MixerTables& tables) {
    bool good = true;
    for (unsigned row = 0; row < 6; ++row) {
        good = read_values(local_store + kMixerFirst + row * 1024, tables.first[row], 256, 0, kTwo) && good;
        good = read_values(local_store + kMixerSecond + row * 256, tables.second[row], 64, 0, kTwo) && good;
        good = read_values(local_store + kMixerThird + row * 64, tables.third[row], 16, 0, kTwo) && good;
        good = read_values(local_store + kMixerFourth + row * 16, tables.fourth[row], 4, 0, kTwo) && good;
        std::memcpy(tables.fourth[row] + 4, tables.fourth[row], 16);
    }
    good = read_values(local_store + kMixerWindow, tables.window, kPoints, kSmall, kTwo) && good;
    for (unsigned i = 0; i < kPoints; ++i) {
        std::uint32_t bits;
        std::memcpy(&bits, reciprocal + i, 4);
        good = good && (bits & 0x7fffffffu) <= kLarge;
        tables.reciprocal[i] = reciprocal[i];
    }
    // The pairs have to name each column once. The program exchanges a number with the one that has
    // its six bits in reverse order, so columns 2n and 2n + 1 come from columns 32 apart.
    std::uint8_t from[64];
    std::uint64_t seen = 0;
    for (unsigned pair = 0; pair < 36; ++pair) {
        const std::uint32_t one = read_word(local_store + kMixerOrder + 8 * pair);
        const std::uint32_t other = read_word(local_store + kMixerOrder + 8 * pair + 4);
        if (one >= 64 || other >= 64 || (seen >> one & 1) || (seen >> other & 1)) return false;
        seen |= std::uint64_t(1) << one | std::uint64_t(1) << other;
        from[one] = std::uint8_t(other);
        from[other] = std::uint8_t(one);
        tables.last_pair[0] = std::uint16_t(place_of_column(one));
        tables.last_pair[1] = std::uint16_t(place_of_column(other));
    }
    if (seen != ~std::uint64_t(0)) return false;
    for (unsigned n = 0; n < 32; ++n) {
        good = good && from[2 * n + 1] == from[2 * n] + 32;
        tables.source[n] = std::uint16_t(place_of_column(from[2 * n]));
    }
    return good;
}

MixerResult mix_forward(const MixerTables& tables, std::uint8_t* input, std::uint8_t* output,
                        std::uint8_t* work, bool windowed, MixerLastPair& last) {
    if (silent(input, 4096)) {
        std::memset(input, 0, 4096);
        std::memset(output, 0, 4096);
        std::memset(work, 0, 4096);
        std::memset(&last, 0, sizeof last);
        return MixerResult::silent;
    }
    const SpuMode mode;
    const bool done = windowed ? forward<true>(tables, input, output, work, last)
                               : forward<false>(tables, input, output, work, last);
    return done ? MixerResult::done : MixerResult::refused;
}

MixerResult mix_inverse(const MixerTables& tables, const std::uint8_t* input, std::uint8_t* output,
                        std::uint8_t* work, std::uint8_t* overlap, MixerLastPair& last) {
    const SpuMode mode;
    if (silent(input, 4096)) {
        if (overlap) {
            if (!silent_overlap(output, overlap)) return MixerResult::refused;
        } else {
            std::memset(output, 0, 4096);
        }
        std::memset(work, 0, 8192);
        std::memset(&last, 0, sizeof last);
        return MixerResult::silent;
    }
    const bool done = overlap ? inverse_overlap(tables, input, output, work, overlap, last)
                              : inverse_window(tables, input, output, work, last);
    return done ? MixerResult::done : MixerResult::refused;
}

} // namespace motorstorm::game

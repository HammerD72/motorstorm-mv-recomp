// A plain form of the two Fourier transforms of the sound mixer, for
// scripts/check_mixer_transform.py.
//
// It works value by value and in place on a local store: every stage reads and writes the two
// work arrays, then the columns are exchanged pair by pair. The arithmetic is the integer form of
// the runtime (spu_float.h), so no host float operation takes part.
#pragma once

#include "mixer_transform.h"
#include "spu_float.h"

#include <cstdint>
#include <cstring>
#include <initializer_list>

namespace reference {

using Word = std::uint32_t;
constexpr Word kSign = 0x80000000u;
constexpr Word kScale = 0x3a800000u; // 1/1024

inline Word add(Word a, Word b) { return spu_sf_add(a, b); }
inline Word subtract(Word a, Word b) { return spu_sf_add(a, b ^ kSign); }
inline Word multiply(Word a, Word b) { return spu_sf_mul(a, b); }
// a * b + c and a * b - c, rounded one time.
inline Word sum(Word a, Word b, Word c) { return spu_sf_madd(a, b, c, 0); }
inline Word difference(Word a, Word b, Word c) { return spu_sf_madd(a, b, c ^ kSign, 0); }

struct Store {
    std::uint8_t* bytes;
    Word get(Word address) const {
        const std::uint8_t* const p = bytes + address;
        return Word(p[0]) << 24 | Word(p[1]) << 16 | Word(p[2]) << 8 | p[3];
    }
    void put(Word address, Word value) const {
        for (int i = 0; i < 4; ++i) bytes[address + Word(i)] = std::uint8_t(value >> (24 - 8 * i));
    }
};

// One stage: groups of four rows with `size` values. A row of factors has `size` values too.
inline void stage(const Store& s, Word a, Word b, Word size, Word factors) {
    for (Word group = 0; group < 1024; group += 4 * size) {
        for (Word i = 0; i < size; ++i) {
            Word x[4], y[4], at[4], f[6];
            for (Word row = 0; row < 4; ++row) {
                at[row] = 4 * (group + row * size + i);
                x[row] = s.get(a + at[row]);
                y[row] = s.get(b + at[row]);
            }
            for (Word row = 0; row < 6; ++row) f[row] = s.get(factors + 4 * (row * size + i));
            const Word xs = add(x[0], x[2]), xd = subtract(x[0], x[2]), ys = add(y[0], y[2]), yd = subtract(y[0], y[2]);
            const Word xt = add(x[1], x[3]), xe = subtract(x[1], x[3]), yt = add(y[1], y[3]), ye = subtract(y[1], y[3]);
            const Word x1 = subtract(xs, xt), y1 = subtract(ys, yt);
            const Word x2 = add(xd, ye), y2 = subtract(yd, xe), x3 = subtract(xd, ye), y3 = add(yd, xe);
            s.put(a + at[0], add(xs, xt));
            s.put(b + at[0], add(ys, yt));
            s.put(a + at[1], difference(x1, f[2], multiply(y1, f[3])));
            s.put(b + at[1], sum(y1, f[2], multiply(x1, f[3])));
            s.put(a + at[2], difference(x2, f[0], multiply(y2, f[1])));
            s.put(b + at[2], sum(x2, f[1], multiply(y2, f[0])));
            s.put(a + at[3], difference(x3, f[4], multiply(y3, f[5])));
            s.put(b + at[3], sum(y3, f[4], multiply(x3, f[5])));
        }
    }
}

// A column: four values in each quarter of an array.
struct Column {
    Word value[4][4];
};
inline Column read_column(const Store& s, Word array, Word column) {
    Column c;
    for (Word q = 0; q < 4; ++q)
        for (Word i = 0; i < 4; ++i) c.value[q][i] = s.get(array + 1024 * q + 16 * column + 4 * i);
    return c;
}
// Writes a column with its rows and columns exchanged. Both also swap their two middle places.
inline void write_turned(const Store& s, Word array, Word column, const Column& c) {
    constexpr Word middle[] = {0, 2, 1, 3};
    for (Word q = 0; q < 4; ++q)
        for (Word i = 0; i < 4; ++i) s.put(array + 1024 * q + 16 * column + 4 * i, c.value[middle[i]][middle[q]]);
}

// What the last pair of columns held before its exchange: [first or second][array a or b].
struct LastPair {
    Column column[2][2];
};

inline void exchange(const Store& s, Word a, Word b, LastPair& last) {
    for (Word pair = 0; pair < 36; ++pair) {
        for (const Word array : {a, b}) {
            const Word one = s.get(motorstorm::game::kMixerOrder + 8 * pair);
            const Word other = s.get(motorstorm::game::kMixerOrder + 8 * pair + 4);
            const Column first = read_column(s, array, one), second = read_column(s, array, other);
            write_turned(s, array, one, second);
            write_turned(s, array, other, first);
            last.column[0][array == b] = first;
            last.column[1][array == b] = second;
        }
    }
}

inline void last_stage(const Store& s, Word a, Word b) {
    for (Word i = 0; i < 256; ++i) {
        Word x[4], y[4];
        for (Word q = 0; q < 4; ++q) {
            x[q] = s.get(a + 4 * (256 * q + i));
            y[q] = s.get(b + 4 * (256 * q + i));
        }
        const Word xs = add(x[0], x[1]), xd = subtract(x[0], x[1]), ys = add(y[0], y[1]), yd = subtract(y[0], y[1]);
        const Word xt = add(x[2], x[3]), xe = subtract(x[2], x[3]), yt = add(y[2], y[3]), ye = subtract(y[2], y[3]);
        const Word xr[] = {add(xs, xt), add(xd, ye), subtract(xs, xt), subtract(xd, ye)};
        const Word yr[] = {add(ys, yt), subtract(yd, xe), subtract(ys, yt), add(yd, xe)};
        for (Word q = 0; q < 4; ++q) {
            s.put(a + 4 * (256 * q + i), xr[q]);
            s.put(b + 4 * (256 * q + i), yr[q]);
        }
    }
}

inline void transform(const Store& s, Word a, Word b, LastPair& last) {
    using namespace motorstorm::game;
    stage(s, a, b, 256, kMixerFirst);
    stage(s, a, b, 64, kMixerSecond);
    stage(s, a, b, 16, kMixerThird);
    stage(s, a, b, 4, kMixerFourth);
    exchange(s, a, b, last);
    last_stage(s, a, b);
}

inline LastPair forward(const Store& s, Word input, Word output, Word work, bool windowed) {
    for (Word i = 0; i < 1024; ++i) {
        if (windowed) s.put(input + 4 * i, multiply(s.get(input + 4 * i), s.get(motorstorm::game::kMixerWindow + 4 * i)));
        s.put(work + 4 * i, 0);
    }
    LastPair last;
    transform(s, input, work, last);
    for (Word i = 0; i < 512; ++i) {
        s.put(output + 8 * i, s.get(input + 4 * i));
        s.put(output + 8 * i + 4, s.get(work + 4 * i));
    }
    return last;
}

// The spectrum with its mirror goes to the work arrays: the real parts, then the imaginary parts.
// The transform gets them in the other order, which makes it the inverse.
inline LastPair spectrum_to_work(const Store& s, Word input, Word work) {
    const Word real = work, imaginary = work + 4096;
    for (Word i = 0; i < 1024; ++i) {
        const Word from = i < 512 ? i : i == 512 ? 511 : 1024 - i;
        s.put(real + 4 * i, s.get(input + 8 * from));
        s.put(imaginary + 4 * i, s.get(input + 8 * from + 4) ^ (i < 512 ? 0 : kSign));
    }
    LastPair last;
    transform(s, imaginary, real, last);
    return last;
}

inline LastPair inverse_overlap(const Store& s, Word input, Word output, Word work, Word overlap) {
    const LastPair last = spectrum_to_work(s, input, work);
    for (Word i = 0; i < 512; ++i) {
        s.put(output + 4 * i, multiply(add(s.get(work + 4 * i), s.get(overlap + 4 * i)), kScale));
        s.put(overlap + 4 * i, s.get(work + 2048 + 4 * i));
    }
    return last;
}

inline LastPair inverse_window(const Store& s, Word input, Word output, Word work, const float* reciprocal) {
    const LastPair last = spectrum_to_work(s, input, work);
    for (Word i = 0; i < 1024; ++i) {
        Word inverse;
        std::memcpy(&inverse, reciprocal + i, 4);
        const Word value = multiply(s.get(work + 4 * i), kScale), quotient = multiply(value, inverse);
        const Word rest = spu_sf_madd(quotient, s.get(motorstorm::game::kMixerWindow + 4 * i), value, kSign);
        s.put(output + 4 * i, sum(rest, inverse, quotient));
    }
    return last;
}

} // namespace reference

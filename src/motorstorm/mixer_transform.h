#pragma once

#include <cstdint>

namespace motorstorm::game {

// The two Fourier transforms of the sound mixer: 1024 points in five stages of
// four. The forward one turns 1024 samples into 512 complex values, the inverse
// one turns them back. All arrays are guest memory: big endian floats.
//
// Each value goes through the same operations in the same order as in the SPU
// program, with rounding toward zero and denormals as zero. So each result has
// the same bits. A zero is always stored as +0, as the SPU has only one zero.
//
// The functions need AVX2 and FMA in the processor and in the operating system.
// They leave the floating-point controls of the caller as they were.

// The parts of the local store that hold the tables. The program computes them
// one time when it starts.
struct MixerRange {
    std::uint32_t address, size;
};
inline constexpr std::uint32_t kMixerOrder = 0x10480;        // 36 pairs of column numbers
inline constexpr std::uint32_t kMixerFourth = 0x10900;       // factors of the fourth stage
inline constexpr std::uint32_t kMixerFirst = 0x10960;        // factors of the first stage
inline constexpr std::uint32_t kMixerSecond = 0x12170;       // factors of the second stage
inline constexpr std::uint32_t kMixerThird = 0x12790;        // factors of the third stage
inline constexpr std::uint32_t kMixerWindow = 0x3cd30;       // the window, 1024 floats
inline constexpr MixerRange kMixerRanges[] = {
    {kMixerOrder, 288}, {kMixerFourth, 96}, {kMixerFirst, 6144},
    {kMixerSecond, 1536}, {kMixerThird, 384}, {kMixerWindow, 4096}};
inline constexpr std::uint32_t kMixerTableBytes = 288 + 96 + 6144 + 1536 + 384 + 4096;

// The tables in host byte order. A stage has six rows of factors: cosine and
// sine for the results 2, 1 and 3 of each group of four.
struct MixerTables {
    alignas(32) float first[6][256];
    alignas(32) float second[6][64];
    alignas(32) float third[6][16];
    alignas(32) float fourth[6][8];
    alignas(32) float window[1024];
    alignas(32) float reciprocal[1024];
    // Between the fourth and the last stage the program exchanges pairs of
    // columns. Here the last stage reads column i from place source[i].
    std::uint16_t source[64];
    std::uint16_t last_pair[2]; // the places of the pair that is exchanged last
};

// Reads the tables from a local store. `reciprocal` holds 1/window as the SPU
// estimates it. Returns false when a value is outside the range that the
// transforms are made for, or when the pairs do not name each column once.
bool read_mixer_tables(const std::uint8_t* local_store, const float* reciprocal, MixerTables& tables);

// The pair of columns that the program exchanges last, before the exchange:
// [first or second of the pair][array][quarter][value]. Parts of it stay in
// registers of the program.
struct MixerLastPair {
    alignas(16) float value[2][2][4][4];
};

enum class MixerResult {
    done,
    silent, // the input was zero: the results are zero and no stage was computed
    refused // a value of 2^63 or more: the SPU has a wider range than the host. Nothing was written.
};

// input: 1024 floats. output: 512 complex values. work: 1024 floats. At the end
// input and work hold the real and the imaginary parts of all 1024 results, as
// the program leaves them. `windowed` multiplies the input by the window first.
MixerResult mix_forward(const MixerTables& tables, std::uint8_t* input, std::uint8_t* output,
                        std::uint8_t* work, bool windowed, MixerLastPair& last);

// input: 512 complex values. work: 2048 floats, at the end the real and then the
// imaginary parts of all 1024 results.
// With an overlap buffer: output gets 512 floats, the first half of the results
// plus the buffer, and the buffer gets the second half.
// Without (nullptr): output gets 1024 floats, the results divided by the window.
MixerResult mix_inverse(const MixerTables& tables, const std::uint8_t* input, std::uint8_t* output,
                        std::uint8_t* work, std::uint8_t* overlap, MixerLastPair& last);

} // namespace motorstorm::game

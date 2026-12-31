#pragma once

#include <cstdint>

namespace motorstorm::game {

// The small loops of the sound mixer and the loop of its race filter, for AVX2 and FMA.
//
// Samples in memory are 32-bit floats with the byte order of the console. The arithmetic is that
// of the SPU: a result is cut, not rounded, a number below 2^-126 is zero, and zero has no sign.
// The caller's floating-point mode does not matter and is the same afterwards.
//
// The SPU goes on counting above 2^128, an x86 processor does not. So each function works in
// passes, the passes of the loop in the game, and stops before the first pass that could need such
// numbers. That pass has then changed nothing, and the code of the game can go on with it.
// Each function does `passes` passes at most and returns how many it did.

// A pass of a mixer loop: 128 bytes, 32 samples. It reads all of them before it writes, as the
// loops of the game do. So the two ranges may overlap.
inline constexpr std::uint32_t mixer_pass_bytes = 128;

// target = gain * source + target, with one rounding. Four gains for each four samples.
std::uint32_t mix_gain_add(std::uint8_t* target, const std::uint8_t* source, const float* gain,
                           std::uint32_t passes);
// target = gain * source
std::uint32_t mix_gain(std::uint8_t* target, const std::uint8_t* source, const float* gain,
                       std::uint32_t passes);
void mix_copy(std::uint8_t* target, const std::uint8_t* source, std::uint32_t passes);
// Fills with 16 bytes over and over.
void mix_fill(std::uint8_t* target, const std::uint8_t* value, std::uint32_t passes);

// The volume of a voice: eight gains, each for four passes, then the eight again for the next
// channel. The gains must not lie in the samples.
inline constexpr std::uint32_t envelope_gains = 8;
inline constexpr std::uint32_t envelope_gain_passes = 4;
std::uint32_t mix_envelope(std::uint8_t* samples, const std::uint8_t* gains, std::uint32_t passes);

// The race filter, for one channel: out = b0 x + b1 x1 + b2 x2 + a1 y1 + a2 y2, added in this
// order with one rounding each. x1 and x2 are the last two inputs, y1 and y2 the last two outputs.
struct FilterState {
    float b0, b1, b2, a1, a2;
    float x1, x2, y1, y2;
};
// A pass: 32 bytes, 8 samples. 64 passes at most. Source and target must not overlap.
// The state ends where the next pass goes on.
inline constexpr std::uint32_t filter_pass_bytes = 32;
inline constexpr std::uint32_t filter_most_passes = 64;
std::uint32_t mix_filter(std::uint8_t* target, const std::uint8_t* source, FilterState& state,
                         std::uint32_t passes);

} // namespace motorstorm::game

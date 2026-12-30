#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace motorstorm::game {

// Four groups of four sample positions, in output order. Each group advances
// from the preceding group by advance; advancing a block produces 16 samples.
struct PcmCubicState {
    std::array<float, 16> positions;
    std::array<float, 4> advance;
};

// How many source samples a run of blocks * 16 output samples can read, counted
// from samples[0]. 0: a position or a step is not finite or is 2^24 or more, or
// a position is negative or becomes negative.
// The number comes from the first positions and the steps alone. No position
// moves further in one step than the step rounded up to a whole sample, because
// the sum of two positive numbers is rounded down. A step back is followed to
// the last position: that one is the smallest.
std::uint64_t pcm_cubic_window(const PcmCubicState& state, std::size_t blocks);

// Normalized signed PCM16, four adjacent samples per cubic interpolation.
// Position i interpolates between samples[i+1] and samples[i+2]. All source
// samples, positions and output storage must be disjoint. Output size must be
// a multiple of 16. The source must cover pcm_cubic_window of the state and the
// output. Invalid inputs throw before changing state/output.
// Requires AVX2/FMA hardware and OS vector-state admission before entry.
// Arithmetic follows the admitted truncate/flush/fused contract; caller FP
// controls and exception flags are restored on success and failure.
void resample_pcm16_cubic(std::span<const std::int16_t> samples,
                         PcmCubicState& state, std::span<float> output);

} // namespace motorstorm::game

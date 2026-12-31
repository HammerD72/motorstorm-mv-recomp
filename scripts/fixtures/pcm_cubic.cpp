#include "pcm_cubic.h"
#include "native_cpu.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <immintrin.h>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace motorstorm::game;

// The byte order of each value of a number of bytes turned around.
void reverse(std::vector<std::uint8_t>& bytes, std::size_t size) {
    for (auto at = bytes.begin(); at != bytes.end(); at += size) std::reverse(at, at + size);
}

// The windows of a list of states: 21 words each, the number of blocks first.
int windows(std::ifstream& in, std::ofstream out) {
    std::uint32_t blocks;
    PcmCubicState state;
    while (in.read(reinterpret_cast<char*>(&blocks), sizeof blocks) && in.read(reinterpret_cast<char*>(&state), sizeof state)) {
        const std::uint64_t window = pcm_cubic_window(state, blocks);
        out.write(reinterpret_cast<const char*>(&window), sizeof window);
    }
    return out ? 0 : 3;
}

int main(int argc, char** argv) {
    try {
        if (argc != 4 || !supports_native_world_transforms()) return 77;
        std::ifstream in(argv[1], std::ios::binary);
        if (std::string(argv[3]) == "windows") return windows(in, std::ofstream(argv[2], std::ios::binary));
        std::uint32_t sizes[3]; in.read(reinterpret_cast<char*>(sizes), sizeof sizes);
        PcmCubicState state; in.read(reinterpret_cast<char*>(&state), sizeof state);
        if (!in || sizes[0] > 16384 || sizes[1] > 4096) return 2;
        // The file is in the byte order of the host, the resampler reads and writes the one of the guest.
        std::vector<std::uint8_t> pcm(sizes[0] * std::size_t(2)), output(sizes[1] * std::size_t(4), 0xcd);
        in.read(reinterpret_cast<char*>(pcm.data()), pcm.size());
        if (!in) return 2;
        reverse(pcm, 2);
        const auto original_pcm = pcm;
        const auto original_state = state;
        auto target = std::span(output);
        if (sizes[2] & 2) target = std::span(reinterpret_cast<std::uint8_t*>(state.positions.data()), 64);
        if (sizes[2] & 4) target = std::span(pcm).first(64);
        const auto caller_csr = (_mm_getcsr() & ~0xe07fu) | 0x1f80u |
                                static_cast<unsigned>(std::stoul(argv[3], nullptr, 0));
        const auto saved_csr = _mm_getcsr(); _mm_setcsr(caller_csr);
        bool rejected = false;
        try { resample_pcm16_cubic(pcm, state, target); }
        catch (const std::invalid_argument&) { rejected = true; }
        if (_mm_getcsr() != caller_csr) throw std::runtime_error("Caller MXCSR changed");
        _mm_setcsr(saved_csr);
        if (pcm != original_pcm) throw std::runtime_error("Source PCM changed");
        if (rejected && (std::memcmp(&state, &original_state, sizeof state) ||
            std::any_of(output.begin(), output.end(), [](std::uint8_t byte) { return byte != 0xcd; })))
            throw std::runtime_error("Partial write on rejected operation");
        reverse(output, 4);
        std::ofstream out(argv[2], std::ios::binary);
        std::uint32_t status = rejected;
        out.write(reinterpret_cast<const char*>(&status), sizeof status);
        out.write(reinterpret_cast<const char*>(&state), sizeof state);
        out.write(reinterpret_cast<const char*>(output.data()), output.size());
        return out ? 0 : 3;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; return 1;
    }
}

// The game reads every shader of a track, a vehicle or a menu while it loads
// (evo::renderer::Shader::Variant::Program::Read, 0x7A8B58). This hook hands the
// microcode of each fragment program to the renderer, which compiles it in the
// background before the first draw. RSX_SHADER_PREPARE=1 enables it.
// Guest addresses are those of the debug ELF.
#include "ppu_recomp.h"
#include <cstdint>
#include <cstdlib>
#include <cstring>

void game_original_program_read(ppu_context*);
extern "C" uint8_t* vm_base;
extern "C" int rsx_shader_prepare_fragment(const void* ucode, std::uint32_t max_bytes,
                                           std::uint32_t ctrl, std::uint32_t cube_mask);

namespace {
bool enabled() {
    static const bool value = [] {
        const char* mode = std::getenv("RSX_SHADER_PREPARE");
        return mode && !std::strcmp(mode, "1");
    }();
    return value;
}

std::uint32_t be32(const std::uint8_t* p) {
    return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3];
}

// The compiled program is a CgBinaryProgram: eight header words, then parameters
// of 48 bytes, the FP description and the microcode. All offsets are from its start.
constexpr std::uint32_t kFragmentProfile = 7004, kParameterBytes = 48;
constexpr std::uint32_t kSampler3D = 1067, kSamplerCube = 1069, kTextureUnit0 = 2048;

void prepare(const std::uint8_t* blob, std::uint32_t size) {
    if (size < 32 || be32(blob) != kFragmentProfile) return;
    const std::uint32_t parameters = be32(blob + 12), array = be32(blob + 16), description = be32(blob + 20);
    const std::uint32_t bytes = be32(blob + 24), ucode = be32(blob + 28);
    if (ucode > size || bytes > size - ucode || bytes < 16 || description > size || size - description < 22) return;
    if (array > size || parameters > (size - array) / kParameterBytes) return;
    std::uint32_t cube = 0;
    for (std::uint32_t i = 0; i < parameters; ++i) {
        const std::uint8_t* p = blob + array + i * kParameterBytes;
        const std::uint32_t type = be32(p), unit = be32(p + 4) - kTextureUnit0;
        if (unit >= 16) continue;
        if (type == kSamplerCube) cube |= 1u << unit;
        if (type == kSampler3D) cube |= 1u << (16 + unit);
    }
    // The shader-control word as cellGcmSetFragmentProgram builds it: registers,
    // 32-bit exports, depth replace and pixel kill.
    const std::uint8_t* d = blob + description;
    const std::uint32_t ctrl = std::uint32_t(d[18]) << 24 | 0x400u | (d[19] ? 0u : 0x40u) |
                               (d[20] ? 0x0Eu : 0u) | (d[21] ? 0x80u : 0u);
    rsx_shader_prepare_fragment(blob + ucode, bytes, ctrl, cube);
}
}

void motorstorm_program_read(ppu_context* context) {
    const std::uint32_t program = static_cast<std::uint32_t>(context->gpr[3]);
    game_original_program_read(context);
    if (!enabled() || !program) return;
    // Program: +4 the loaded bytes, +8 their size.
    const std::uint32_t blob = be32(vm_base + program + 4), size = be32(vm_base + program + 8);
    if (blob && size <= 0x100000u && blob <= 0xFFFFFFFFu - size) prepare(vm_base + blob, size);
}

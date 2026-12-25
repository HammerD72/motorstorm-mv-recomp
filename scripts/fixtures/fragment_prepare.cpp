// Authored Cg program blobs for src/motorstorm/fragment_prepare.cpp. No game data.
#include "ppu_recomp.h"
#include <cstdio>
#include <cstring>
#include <vector>

void motorstorm_program_read(ppu_context*);
static std::vector<std::uint8_t> memory(0x10000);
extern "C" { std::uint8_t* vm_base = memory.data(); }

static const std::uint32_t kProgram = 0x100, kBlob = 0x1000;
static std::vector<std::uint8_t> loaded;
static int originals, calls;
static std::uint32_t seen_offset, seen_bytes, seen_ctrl, seen_cube;

static void put32(std::uint8_t* p, std::uint32_t v) {
    p[0] = std::uint8_t(v >> 24); p[1] = std::uint8_t(v >> 16); p[2] = std::uint8_t(v >> 8); p[3] = std::uint8_t(v);
}
// The game function reads the blob, stores its address and size, and may change r3.
void game_original_program_read(ppu_context* context) {
    ++originals;
    std::memcpy(memory.data() + kBlob, loaded.data(), loaded.size());
    put32(memory.data() + kProgram + 4, kBlob);
    put32(memory.data() + kProgram + 8, std::uint32_t(loaded.size()));
    context->gpr[3] = 0xDEAD;
}
extern "C" int rsx_shader_prepare_fragment(const void* ucode, std::uint32_t bytes, std::uint32_t ctrl, std::uint32_t cube) {
    ++calls;
    seen_offset = std::uint32_t(static_cast<const std::uint8_t*>(ucode) - memory.data() - kBlob);
    seen_bytes = bytes; seen_ctrl = ctrl; seen_cube = cube;
    return 1;
}
struct Sampler { std::uint32_t type, unit; };
static std::vector<std::uint8_t> blob(std::uint32_t profile, const std::vector<Sampler>& samplers, std::uint8_t registers,
                                      std::uint8_t h0, std::uint8_t depth, std::uint8_t kill) {
    const std::uint32_t array = 32, count = std::uint32_t(samplers.size()), program = array + 48 * count, ucode = program + 32, size = 48;
    std::vector<std::uint8_t> b(ucode + size);
    const std::uint32_t words[8] = {profile, 6, std::uint32_t(b.size()), count, array, program, size, ucode};
    for (int i = 0; i < 8; ++i) put32(&b[i * 4], words[i]);
    for (std::uint32_t i = 0; i < count; ++i) {
        put32(&b[array + 48 * i], samplers[i].type);
        put32(&b[array + 48 * i + 4], 2048 + samplers[i].unit);
    }
    b[program + 18] = registers; b[program + 19] = h0; b[program + 20] = depth; b[program + 21] = kill;
    return b;
}
static bool load(const std::vector<std::uint8_t>& data) {
    loaded = data; calls = 0; originals = 0;
    ppu_context context{}; context.gpr[3] = kProgram;
    motorstorm_program_read(&context);
    return originals == 1 && context.gpr[3] == 0xDEAD;
}
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main(int argc, char** argv) {
    const auto plain = blob(7004, {{1066, 0}, {1069, 2}, {1067, 1}, {1045, 5}, {1069, 100}}, 3, 0, 0, 0);
    if (argc > 1 && !std::strcmp(argv[1], "off")) {
        CHECK(load(plain) && calls == 0);
        std::puts("fragment prepare: passed"); return 0;
    }
    CHECK(load(plain) && calls == 1);
    CHECK(seen_offset == 32 + 48 * 5 + 32 && seen_bytes == 48);
    CHECK(seen_cube == ((1u << 2) | (1u << 17)));        // unit 100 and other types are ignored
    CHECK(seen_ctrl == (0x03000000u | 0x440u));          // 32-bit exports
    CHECK(load(blob(7004, {}, 2, 1, 0, 0)) && calls == 1 && seen_ctrl == 0x02000400u && seen_cube == 0);
    CHECK(load(blob(7004, {}, 2, 1, 1, 0)) && seen_ctrl == 0x0200040Eu);
    CHECK(load(blob(7004, {}, 2, 1, 0, 1)) && seen_ctrl == 0x02000480u);
    CHECK(load(blob(7003, {}, 2, 0, 0, 0)) && calls == 0);   // a vertex program
    // A field that points outside the blob gives no call.
    for (int word : {3, 4, 5, 6, 7}) {
        auto bad = plain; put32(&bad[word * 4], 0x7FFFFFF0u);
        CHECK(load(bad) && calls == 0);
        put32(&bad[word * 4], 0xFFFFFFF0u);
        CHECK(load(bad) && calls == 0);
    }
    auto cut = plain; cut.resize(cut.size() - 1); CHECK(load(cut) && calls == 0);
    cut.resize(31); CHECK(load(cut) && calls == 0);
    std::puts("fragment prepare: passed");
    return 0;
}

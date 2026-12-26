// Authored race objects for src/motorstorm/ai_drive.cpp. No game data.
#include "ppu_recomp.h"
#include <cstdio>
#include <cstring>
#include <vector>

void motorstorm_ai_race_god_update(ppu_context*);
static std::vector<std::uint8_t> memory(0x10200000);
extern "C" { std::uint8_t* vm_base = memory.data(); }

static const std::uint32_t kGod = 0x1000, kManager = 0x20000, kClient = 0x40000, kSettings = 0x50000;
static int updates, calls;
static std::uint64_t seen_this, seen_value;

static void put32(std::uint32_t at, std::uint32_t v) {
    std::uint8_t* p = memory.data() + at;
    p[0] = std::uint8_t(v >> 24); p[1] = std::uint8_t(v >> 16); p[2] = std::uint8_t(v >> 8); p[3] = std::uint8_t(v);
}
static std::uint32_t driver_word(std::uint32_t driver) { return kManager + driver * 0x450 + 0x1D8; }
// The game function may leave any value in r3 and r4.
void game_original_ai_race_god_update(ppu_context* context) { ++updates; context->gpr[3] = 0xDEAD; context->gpr[4] = 0xBEEF; }
void func_0014C68C(ppu_context* context) {
    ++calls; seen_this = context->gpr[3]; seen_value = context->gpr[4];
    const std::uint8_t* p = memory.data() + kGod + 0x114;
    put32(driver_word(std::uint32_t(p[2]) << 8 | p[3]), 1);
    memory[kClient + 0x11] = 0;
}
static void race(std::uint32_t driver) {
    std::memset(memory.data(), 0, 0x60000);
    put32(0x10138DA8, kManager); put32(0x10138E00, kClient); put32(0x10138E48, kSettings);
    put32(kGod + 0x114, driver); memory[kClient + 0x11] = 1;
    updates = calls = 0; seen_this = seen_value = 0;
}
static void frame(std::uint32_t god = kGod) { ppu_context context{}; context.gpr[3] = god; motorstorm_ai_race_god_update(&context); }
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main(int argc, char** argv) {
    race(11); frame();
    if (argc > 1 && !std::strcmp(argv[1], "off")) {
        CHECK(updates == 1 && calls == 0 && memory[kClient + 0x11] == 1);
        std::puts("ai drive: passed"); return 0;
    }
    CHECK(updates == 1 && calls == 1 && seen_this == kGod && seen_value == 1);
    frame(); CHECK(updates == 2 && calls == 1);                              // nothing to do
    memory[kClient + 0x11] = 1; frame(); CHECK(calls == 2);                  // the pad came back after a reset
    put32(driver_word(11), 0); frame(); CHECK(calls == 3);                   // the game took the driver back
    race(0); frame(); CHECK(calls == 1);
    race(0xFFFFFFFFu); frame(); CHECK(updates == 1 && calls == 0);           // no player in the race
    race(32); frame(); CHECK(calls == 0);
    race(3); put32(0x10138DA8, 0); frame(); CHECK(calls == 0);               // no race
    race(3); put32(0x10138E00, 0); frame(); CHECK(calls == 0);
    race(3); put32(kSettings + 0xDC, 1); frame(); CHECK(calls == 0);         // an online race
    race(3); put32(0x10138E48, 0); frame(); CHECK(calls == 0);                // no settings object
    race(3); put32(kSettings + 0xDC, 2); frame(); CHECK(calls == 0);         // unknown mode
    race(3); frame(0); CHECK(updates == 1 && calls == 0);
    std::puts("ai drive: passed");
    return 0;
}

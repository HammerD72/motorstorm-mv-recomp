// Authored race objects for src/motorstorm/ai_drive.cpp. No game data.
#include "ppu_recomp.h"
#include <cstdio>
#include <cstring>
#include <vector>

void motorstorm_ai_race_god_update(ppu_context*);
static std::vector<std::uint8_t> memory(0x10200000);
extern "C" { std::uint8_t* vm_base = memory.data(); }

static const std::uint32_t kGod = 0x1000, kManager = 0x20000, kClient = 0x40000, kSettings = 0x50000;
static const std::uint32_t kConstruct = 0x2000, kFlow = 0x3000;
static int updates, calls, resets;
static std::uint64_t seen_this, seen_value;

static void put32(std::uint32_t at, std::uint32_t v) {
    std::uint8_t* p = memory.data() + at;
    p[0] = std::uint8_t(v >> 24); p[1] = std::uint8_t(v >> 16); p[2] = std::uint8_t(v >> 8); p[3] = std::uint8_t(v);
}
static std::uint32_t get32(std::uint32_t at) {
    const std::uint8_t* p = memory.data() + at;
    return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3];
}
static std::uint32_t driver_word(std::uint32_t driver) { return kManager + driver * 0x450 + 0x1D8; }
static std::uint32_t handbrake(std::uint32_t driver) { return kManager + driver * 0x450 + 0x9C; }
static const std::uint32_t kState = 0x52000;   // the AIDriverState of the player
static std::uint32_t player() { return get32(kGod + 0x114); }
// The game function may leave any value in r3 and r4.
void game_original_ai_race_god_update(ppu_context* context) {
    ++updates;
    context->gpr[3] = 0xDEAD;
    context->gpr[4] = 0xBEEF;
    context->lr = 0;
}
void func_0014C68C(ppu_context* context) {
    ++calls; seen_this = context->gpr[3]; seen_value = context->gpr[4];
    put32(driver_word(player()), 1); put32(handbrake(player()), 0);
    memory[kClient + 0x11] = 0;
}
static void reset() { memory[kClient + 0x11] = 1; put32(kState + 0x30, 0x3F000000); }   // the pad drives again after it, and the vehicle waits for it
void func_0014C9B4(ppu_context* context) { ++resets; seen_this = context->gpr[3]; reset(); }
static bool drives() { return !get32(kState + 0x30) && !get32(handbrake(player())); }
static const std::uint32_t kGlobals = 0x58000;
static void at(std::uint32_t driver, float x, float y, float z) {
    const float place[] = {x, y, z};
    for (std::uint32_t i = 0; i < 3; ++i) { std::uint32_t bits; std::memcpy(&bits, &place[i], 4); put32(kManager + driver * 0x450 + 0xF0 + 4 * i, bits); }
}
static void race(std::uint32_t driver) {
    std::memset(memory.data(), 0, 0x60000);
    put32(0x10138DA8, kManager); put32(0x10138E00, kClient); put32(0x10138E48, kSettings);
    put32(kConstruct + 0x48, kFlow);
    put32(kFlow + 0x68, 14);
    put32(kGod + 0x114, driver); memory[kClient + 0x11] = 1;
    if (driver < 32) put32(kManager + driver * 0x450 + 0x26C, kState);
    updates = calls = resets = 0; seen_this = seen_value = 0;
    put32(0x10138E40, kGlobals); put32(kGlobals + 0x64, 16000);
}
static void frame(std::uint32_t god = kGod, std::uint32_t caller = 0x004EBF80) {
    if (get32(kState + 0x30)) {   // AIDriverState::Update earlier in the frame: nobody uses the pad
        put32(kState + 0x30, 0x3BA3D70A); put32(driver_word(player()), 1); put32(handbrake(player()), 0x3F800000);
    }
    ppu_context context{};
    context.gpr[3] = god;
    context.lr = caller;
    context.gpr[caller == 0x004EAF00 ? 29 : 30] = kConstruct;
    motorstorm_ai_race_god_update(&context);
}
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
    for (auto caller : {0x004EBF80u, 0x004EAF00u}) {
        race(14);
        for (auto state : {4u, 9u, 12u, 13u}) {
            put32(kFlow + 0x68, state);
            frame(kGod, caller);
            CHECK(calls == 0 && memory[kClient + 0x11] == 1);
        }
        put32(kFlow + 0x68, 14);
        frame(kGod, caller);
        CHECK(updates == 5 && calls == 1 && memory[kClient + 0x11] == 0);
        memory[kClient + 0x11] = 1;
        put32(kFlow + 0x68, 15);
        frame(kGod, caller);
        CHECK(calls == 1 && memory[kClient + 0x11] == 1);
    }
    race(14); frame(kGod, 0); CHECK(updates == 1 && calls == 0);
    race(14); put32(kConstruct + 0x48, 0); frame(); CHECK(calls == 0);
    race(0); frame(); CHECK(calls == 1);
    race(0xFFFFFFFFu); frame(); CHECK(updates == 1 && calls == 0);           // no player in the race
    race(19); frame(); CHECK(calls == 1);                                    // the last one
    race(20); frame(); CHECK(calls == 0);
    race(3); put32(kManager + 3 * 0x450 + 0x26C, 0); frame(); CHECK(updates == 1 && calls == 0);   // no driver there
    // Each reset makes the vehicle wait for the pad. Nobody presses it.
    race(7); reset(); CHECK(!drives()); frame(); CHECK(calls == 1 && drives());
    frame(); CHECK(calls == 1 && drives());
    reset(); frame(); CHECK(calls == 2 && drives());
    memory[kState + 0x5] = 0xEE; memory[kState + 0x2F] = 0xEE; memory[kState + 0x34] = 0xEE; reset(); frame();
    CHECK(drives() && memory[kState + 0x5] == 0xEE && memory[kState + 0x2F] == 0xEE && memory[kState + 0x34] == 0xEE);
    race(3); put32(0x10138DA8, 0); put32(3 * 0x450 + 0x26C, kState); frame(); CHECK(calls == 0);   // no race
    race(3); put32(0x10138E00, 0); frame(); CHECK(calls == 0);
    race(3); put32(kSettings + 0xDC, 1); frame(); CHECK(calls == 0);         // an online race
    race(3); put32(0x10138E48, 0); frame(); CHECK(calls == 0);                // no settings object
    race(3); put32(kSettings + 0xDC, 2); frame(); CHECK(calls == 0);         // unknown mode
    race(3); put32(kManager + 0x26C, kState); frame(0); CHECK(updates == 1 && calls == 0);
    // A vehicle that stands still: 250 frames of 16 ms are the four seconds.
    race(5); at(5, 100, 5, 7); frame(); frame();                             // the AI takes over; the spot
    for (int i = 0; i < 249; ++i) { at(5, 100.5f, 5, 7.f + (i & 1) * 0.5f); frame(); }
    CHECK(resets == 0 && calls == 1);
    put32(kGlobals + 0x64, 0); for (int i = 0; i < 50; ++i) frame();         // a pause
    CHECK(resets == 0);
    put32(kGlobals + 0x64, 16000); frame();
    CHECK(resets == 1 && calls == 1 && seen_this == kGod && !drives());
    frame(); CHECK(calls == 2 && resets == 1 && drives());                   // the AI again
    for (int i = 0; i < 249; ++i) frame();
    CHECK(resets == 1); frame(); CHECK(resets == 2);
    frame(); for (int i = 0; i < 240; ++i) frame();                          // it drives off in time, also straight up or down
    at(5, 100, 6.6f, 7); frame(); for (int i = 0; i < 240; ++i) frame();
    at(5, 101.5f, 6.6f, 7); frame(); for (int i = 0; i < 240; ++i) frame();
    at(5, 101.5f, 6.6f, 5); frame(); for (int i = 0; i < 240; ++i) frame();
    CHECK(resets == 2 && calls == 3);
    for (int i = 0; i < 600; ++i) { at(5, 101.5f + i, 6.6f, 5); frame(); }
    CHECK(resets == 2);
    memory[kState + 0x5] = 1; for (int i = 0; i < 600; ++i) frame();         // dead: the game puts it back itself
    CHECK(resets == 2); memory[kState + 0x5] = 0;
    put32(kFlow + 0x68, 15); for (int i = 0; i < 600; ++i) frame();          // after the race
    CHECK(resets == 2);
    put32(kFlow + 0x68, 14); put32(0x10138E40, 0); put32(0x64, 16000); for (int i = 0; i < 600; ++i) frame();
    CHECK(resets == 2);
    std::puts("ai drive: passed");
    return 0;
}

// Authored frames for src/motorstorm/screen_mud.cpp. No game data.
// argv[1] = off: the game function runs in each frame. on: 30 times per second.
#include "ppu_recomp.h"
#include <cstdio>
#include <cstring>
#include <vector>

void motorstorm_camera_splats_update(ppu_context*);
static std::vector<std::uint8_t> memory(0x10200000);
extern "C" { std::uint8_t* vm_base = memory.data(); }

static const std::uint32_t kGlobals = 0x1000, kLens = 0x5000, kOtherLens = 0x6000;
static int steps;
static std::uint64_t seenLens, seenCut;
static std::int64_t now = 5000000000; // more than 32 bits hold

static void put32(std::uint32_t at, std::uint32_t v) {
    std::uint8_t* p = memory.data() + at;
    p[0] = std::uint8_t(v >> 24); p[1] = std::uint8_t(v >> 16); p[2] = std::uint8_t(v >> 8); p[3] = std::uint8_t(v);
}
// The game function may leave any value in r3 and r4.
void game_original_camera_splats_update(ppu_context* context) {
    ++steps;
    seenLens = context->gpr[3]; seenCut = context->gpr[4];
    context->gpr[3] = 0xDEAD; context->gpr[4] = 0xBEEF;
}
// One frame that comes `passed` microseconds after the last one. Returns the steps of the lens in it.
static int frame(std::int64_t passed, bool cut = false, std::uint32_t object = kLens) {
    now += passed;
    put32(kGlobals + 0x98, std::uint32_t(std::uint64_t(now) >> 32));
    put32(kGlobals + 0x9C, std::uint32_t(now));
    ppu_context context{};
    context.gpr[3] = object;
    context.gpr[4] = cut;
    const int before = steps;
    motorstorm_camera_splats_update(&context);
    return steps - before;
}
// The steps of `seconds` with frames of the given lengths, one after the other.
static int run(double seconds, const std::vector<int>& lengths) {
    const int before = steps;
    std::int64_t left = std::int64_t(seconds * 1e6);
    for (std::size_t i = 0; left > 0; ++i) { const int length = lengths[i % lengths.size()]; frame(length); left -= length; }
    return steps - before;
}
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
#define NEAR(value, wanted) do { const int v = (value); if (v < (wanted) - 1 || v > (wanted) + 1) { std::printf("line %d: %d steps, wanted %d\n", __LINE__, v, (wanted)); return 1; } } while (0)

int main(int argc, char** argv) {
    put32(0x10138E40, kGlobals);
    CHECK(frame(0) == 1 && seenLens == kLens && seenCut == 0);        // the first frame of a lens
    if (argc > 1 && !std::strcmp(argv[1], "off")) {
        for (int i = 0; i < 100; ++i) CHECK(frame(6250) == 1);
        std::puts("screen mud: passed"); return 0;
    }
    // A game at 30 frames per second takes one step per frame, also with uneven frames.
    for (int i = 0; i < 300; ++i) CHECK(frame(33333) == 1);
    for (int i = 0; i < 300; ++i) CHECK(frame(i & 1 ? 32100 : 34566) == 1);
    // A slower game too: a longer frame of the console was one step.
    for (int i = 0; i < 100; ++i) CHECK(frame(50000) == 1);
    for (int i = 0; i < 100; ++i) CHECK(frame(120000) == 1);
    CHECK(frame(6250) == 0);                                          // nothing is left of the long frames
    // A faster game takes 30 steps per second.
    frame(0, true);
    NEAR(run(100, {16667}), 3000);
    NEAR(run(100, {22222}), 3000);
    NEAR(run(100, {25000}), 3000);
    NEAR(run(100, {7692}), 3000);
    NEAR(run(100, {5000, 9000, 6100, 4900, 21000}), 3000);
    NEAR(run(100, {1000}), 3000);
    // One long frame is one step, and the steps after it keep their pace.
    CHECK(frame(700000) == 1);
    NEAR(run(1, {6250}), 30);
    // A camera cut empties the lens: at once, and the time counts from there.
    frame(0, true);
    CHECK(frame(6000) == 0 && frame(6000, true) == 1 && seenCut == 1 && seenLens == kLens);
    CHECK(frame(1000, true) == 1);
    CHECK(frame(28000) == 0 && frame(5000) == 1 && seenCut == 0);
    CHECK(frame(6000) == 0);
    // Another lens (a new race) starts at once.
    CHECK(frame(6000, false, kOtherLens) == 1 && seenLens == kOtherLens);
    CHECK(frame(6000, false, kOtherLens) == 0);
    // The time does not fit in 32 bits: a frame over the end of the low word is a frame like the others.
    now = 0x1FFFFF000; frame(0, true, kOtherLens);
    CHECK(frame(6000, false, kOtherLens) == 0);
    // The timer starts again.
    CHECK(frame(-4000000000, false, kOtherLens) == 1);
    CHECK(frame(6000, false, kOtherLens) == 0);
    // Without the variables of the game each frame runs it.
    put32(0x10138E40, 0);
    for (int i = 0; i < 10; ++i) CHECK(frame(6000, false, kOtherLens) == 1);
    std::puts("screen mud: passed");
    return 0;
}

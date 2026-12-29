// Authored frames for src/motorstorm/screen_mud.cpp. No game data.
// argv[1] = off: the game function runs in each frame. on: 30 times per second.
#include "ppu_recomp.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

void motorstorm_camera_splats_update(ppu_context*);
static std::vector<std::uint8_t> memory(0x10200000);
extern "C" { std::uint8_t* vm_base = memory.data(); }

static const std::uint32_t kGlobals = 0x1000, kLens = 0x5000, kOtherLens = 0x6000;
static int steps;
static std::uint64_t seenLens, seenCut;
// The views of the lens (an address each), and what the last call drew.
static const std::uint32_t kDustView = 0x7000, kMud = 0x7400, kPicture = 0x7800, kMotion = 0x7C00;
static struct { int dust, life, mud, picture, waiting; } drawn;
static std::int64_t now = 5000000000; // more than 32 bits hold

static void put32(std::uint32_t at, std::uint32_t v) {
    std::uint8_t* p = memory.data() + at;
    p[0] = std::uint8_t(v >> 24); p[1] = std::uint8_t(v >> 16); p[2] = std::uint8_t(v >> 8); p[3] = std::uint8_t(v);
}
static std::uint32_t get32(std::uint32_t at) {
    const std::uint8_t* p = memory.data() + at;
    return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3];
}
static void draw(std::uint32_t view) { drawn.mud += view == kMud; drawn.picture += view == kPicture; }
// What CameraSplats::Update does to its object, step by step. It may leave any value in
// r3 and r4.
void game_original_camera_splats_update(ppu_context* context) {
    ++steps;
    seenLens = context->gpr[3]; seenCut = context->gpr[4];
    const std::uint32_t lens = std::uint32_t(seenLens);
    drawn = {};
    for (std::uint32_t at = 0x240; at < 0x280; at += 4) put32(lens + at, get32(lens + at) + 0x1111);
    memory[lens + 0x280] = 1;
    put32(lens + 0x298, get32(lens + 0x298) - 7);
    draw(get32(lens + 0x30));
    for (std::uint32_t i = 0; i < 12; ++i) {
        const std::uint32_t life = lens + 0x68 + i * 0x1C + 0x10;
        if (seenCut) put32(life, 0);
        if (get32(life)) { ++drawn.dust; drawn.life += int(get32(life)); put32(life, get32(life) - 1); }
    }
    const std::uint32_t mud = get32(lens + 0x20);
    if (get32(lens + 0x228)) { drawn.waiting = int(get32(lens + 0x228)); put32(lens + 0x228, 0); draw(mud); }
    else if (get32(mud + 0x274)) draw(mud);
    put32(mud + 0x274, 0);
    put32(lens + 0x38, 1);
    draw(mud);
    draw(get32(lens + 0x24));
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
    if (argc > 2 && !std::strcmp(argv[1], "log")) {
        // Frames of the given length for three seconds, then the timer starts again for one
        // second more. The hook prints one line each second; scripts/check_screen_mud.py reads them.
        const int length = std::atoi(argv[2]);
        for (int second = 0; second < 3; ++second) for (int left = 1000000; left > 0; left -= length) frame(length);
        now -= 4000000000; frame(length);
        for (int left = 1000000; left > 0; left -= length) frame(length);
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
    // The spots of dust are drawn in each frame, and get older 30 times per second.
    now = 5000000000; frame(0, true);
    put32(kLens + 0x0C, kDustView); put32(kLens + 0x20, kMud); put32(kLens + 0x24, kPicture); put32(kLens + 0x30, kMotion);
    put32(kPicture + 0x274, 1); put32(kMotion + 0x274, 0x5A5A5A5A);
    for (const std::uint32_t i : {0u, 5u, 11u}) put32(kLens + 0x68 + i * 0x1C + 0x10, 150);
    int aged = 0, frames = 0;
    for (std::int64_t left = 5000000; left > 0; left -= 6250, ++frames) {
        const std::vector<std::uint8_t> before(memory.begin() + kLens, memory.begin() + kLens + 0x300);
        const int life = 150 - aged;
        if (frames % 7 == 3) put32(kLens + 0x228, 3);                 // new spots of mud, they wait for a step
        const std::uint32_t waiting = get32(kLens + 0x228);
        if (!life) break;
        CHECK(frame(6250) == 1 && drawn.dust == 3 && drawn.life == 3 * life);
        if (get32(kLens + 0x68 + 0x10) == std::uint32_t(life)) {       // no step: only the dust was drawn
            CHECK(!drawn.mud && !drawn.picture && !drawn.waiting && get32(kLens + 0x228) == waiting);
            put32(kLens + 0x228, 0);
            std::vector<std::uint8_t> after(memory.begin() + kLens, memory.begin() + kLens + 0x300);
            std::memcpy(&after[0x228], &before[0x228], 4);
            CHECK(after == before && get32(kMotion + 0x274) == 0x5A5A5A5A);
            put32(kLens + 0x228, waiting);
        } else {
            ++aged;
            CHECK(drawn.mud >= 1 && drawn.picture == 1 && std::uint32_t(drawn.waiting) == waiting && !get32(kLens + 0x228));
        }
    }
    CHECK(aged >= 149 && aged <= 150 && frames >= 795);
    run(0.1, {6250});
    CHECK(get32(kLens + 0x68 + 5 * 0x1C + 0x10) == 0 && !drawn.dust);
    NEAR(run(100, {6250}), 3000);                                     // a lens without dust: the steps only
    // One spot is enough, also the last one.
    put32(kLens + 0x68 + 11 * 0x1C + 0x10, 150);
    CHECK(run(1, {6250}) == 160);
    // A cut takes the dust away at once.
    CHECK(frame(100, true) == 1 && !drawn.dust && frame(6250) == 0);
    // Without the variables of the game each frame runs it.
    put32(0x10138E40, 0);
    for (int i = 0; i < 10; ++i) CHECK(frame(6000, false, kOtherLens) == 1);
    std::puts("screen mud: passed");
    return 0;
}

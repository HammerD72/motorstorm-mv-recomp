// The switches MOTION BLUR and SCREEN SHAKE in an authored frame, for src/motorstorm/camera_motion.cpp. No game data.
#include "motorstorm/camera_motion.h"
#include "ppu_recomp.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

void motorstorm_blur_strength(ppu_context*);
void motorstorm_camera_shaken(ppu_context*);

static std::vector<std::uint8_t> memory(0x10000);
extern "C" std::uint8_t* vm_base;
std::uint8_t* vm_base = memory.data();

namespace {
enum : std::uint32_t { ENVIRONMENT = 0x1000, SHAKE = 0x3000, MATRIX = 0x4000 };
double strength;
int blurs, shakes, bad;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); ++bad; } } while (0)

// One frame: the strength that the world gets for the one of the game, and whether the matrix of the camera moved.
struct Frame { double blur; bool moved; };
Frame frame(double blur) {
    ppu_context c{};
    memory.assign(memory.size(), 0x55);
    strength = -1;
    c.gpr[3] = ENVIRONMENT; c.fpr[1] = blur; c.fpr[2] = 7;
    motorstorm_blur_strength(&c);
    CHECK(c.fpr[2] == 7);
    c.gpr[3] = SHAKE; c.gpr[4] = MATRIX;
    motorstorm_camera_shaken(&c);
    return {strength, memory[MATRIX] != 0x55};
}
bool is(Frame f, double blur, bool moved) { return f.blur == blur && f.moved == moved; }
}  // namespace

void game_original_blur_strength(ppu_context* c) {
    CHECK(c->gpr[3] == ENVIRONMENT);
    strength = c->fpr[1];
    ++blurs;
}
void game_original_camera_shaken(ppu_context* c) { memory[std::uint32_t(c->gpr[4])] = 1; ++shakes; }

int main(int, char** arguments) {
    const bool blur = arguments[1][0] == '1', shake = arguments[2][0] == '1';   // what the switches say at the start
    CHECK(is(frame(0.75), blur ? 0.75 : 0, shake) && is(frame(0), 0, shake));
    CHECK(blurs == 2 && shakes == (shake ? 2 : 0));
    camera_motion::blur.choose("0");    // the menu, while the game runs
    CHECK(is(frame(1), 0, shake));
    camera_motion::shake.choose("0");
    CHECK(is(frame(1), 0, false));
    camera_motion::blur.choose("1");
    CHECK(is(frame(1), 1, false) && is(frame(0), 0, false));
    camera_motion::shake.choose("1");
    CHECK(is(frame(1), 1, true));
    camera_motion::shake.choose("off");   // not a value: the game as it is
    camera_motion::blur.choose("");
    CHECK(is(frame(1), 1, true) && blurs == 8);
    if (bad) return 1;
    std::puts("camera motion: passed");
    return 0;
}

// The switches MOTION BLUR and SCREEN SHAKE in an authored frame, for src/motorstorm/camera_motion.cpp. No game data.
#include "motorstorm/camera_motion.h"
#include "ppu_recomp.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

void motorstorm_blur_camera(ppu_context*);
void motorstorm_blur_object(ppu_context*);
void motorstorm_camera_shaken(ppu_context*);

static std::vector<std::uint8_t> memory(0x10000);
extern "C" std::uint8_t* vm_base;
std::uint8_t* vm_base = memory.data();
extern "C" thread_local void (*g_trampoline_fn)(void*);
thread_local void (*g_trampoline_fn)(void*) = nullptr;

namespace {
enum : std::uint32_t { SETUP = 0x800, SYSTEM = 0x1000, VIEW = 0x2000, SHAKE = 0x3000, MATRIX = 0x4000, TECHNIQUE = 0x5000, LAST = 0xB0 };
int cameras, objects, shakes, bad, seen;
bool jump;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); ++bad; } } while (0)

void fill(std::uint32_t at, std::uint8_t value) { std::memset(memory.data() + at, value, 64); }
int all(std::uint32_t at) {   // the value of all 64 bytes, or -1
    for (int i = 1; i < 64; ++i) if (memory[at + i] != memory[at]) return -1;
    return memory[at];
}

// One frame: the movement of the camera that the pass gets, whether an object moves, and whether the camera shakes.
struct Frame { bool moved, object, shaken; };
Frame frame(bool with_view = true) {
    ppu_context c{};
    memory.assign(memory.size(), 0x55);
    for (int i = 0; i < 4; ++i) memory[SYSTEM + 0x10 + i] = 0;
    if (with_view) memory[SYSTEM + 0x12] = VIEW >> 8;
    fill(VIEW + 0xB0, 7);          // the view matrix of now
    fill(SYSTEM + LAST, 3);        // the one of the last frame
    const std::vector<std::uint8_t> before = memory;
    seen = 0;
    c.gpr[3] = SETUP; c.gpr[4] = SYSTEM; c.gpr[5] = TECHNIQUE;
    try { motorstorm_blur_camera(&c); } catch (int) {}
    CHECK(memory == before && !g_trampoline_fn);   // the game has its numbers back
    const int had = objects;
    c.gpr[3] = SETUP; c.gpr[4] = SYSTEM;
    motorstorm_blur_object(&c);
    c.gpr[3] = SHAKE; c.gpr[4] = MATRIX;
    motorstorm_camera_shaken(&c);
    CHECK(seen == 7 || seen == 3);
    return {seen == 3, objects != had, memory[MATRIX] != 0x55};
}
bool is(Frame f, bool blur, bool shake) { return f.moved == blur && f.object == blur && f.shaken == shake; }
void rest(void*) { seen = all(SYSTEM + LAST); }
}  // namespace

// The matrices are read in the last call of the function, which its caller makes.
void game_original_blur_camera(ppu_context* c) {
    CHECK(c->gpr[3] == SETUP && c->gpr[4] == SYSTEM && c->gpr[5] == TECHNIQUE);
    ++cameras;
    if (jump) { rest(nullptr); throw 1; }
    if (camera_motion::blur.on() || !memory[SYSTEM + 0x12]) rest(nullptr);
    else g_trampoline_fn = rest;
}
void game_original_blur_object(ppu_context* c) { CHECK(c->gpr[3] == SETUP && c->gpr[4] == SYSTEM); ++objects; }
void game_original_camera_shaken(ppu_context* c) { memory[std::uint32_t(c->gpr[4])] = 1; ++shakes; }

int main(int, char** arguments) {
    const bool blur = arguments[1][0] == '1', shake = arguments[2][0] == '1';   // what the switches say at the start
    CHECK(is(frame(), blur, shake) && is(frame(), blur, shake));
    CHECK(cameras == 2 && objects == (blur ? 2 : 0) && shakes == (shake ? 2 : 0));
    camera_motion::blur.choose("0");    // the menu, while the game runs
    CHECK(is(frame(), false, shake));
    CHECK(frame(false).moved);          // no view: nothing to take the matrix from
    jump = true;
    CHECK(is(frame(), false, shake));   // the numbers are back after a jump too
    jump = false;
    camera_motion::shake.choose("0");
    CHECK(is(frame(), false, false));
    camera_motion::blur.choose("1");
    CHECK(is(frame(), true, false));
    camera_motion::shake.choose("1");
    CHECK(is(frame(), true, true));
    camera_motion::shake.choose("off");   // not a value: the game as it is
    camera_motion::blur.choose("");
    CHECK(is(frame(), true, true) && cameras == 9);
    if (bad) return 1;
    std::puts("camera motion: passed");
    return 0;
}

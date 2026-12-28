// The flat layer of an authored game for src/motorstorm/picture_shape.cpp. No game data: each stand-in of a game
// function does with the points what the function does with them.
#include "ppu_recomp.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

void motorstorm_sys_aspect_ratio(ppu_context*);
void motorstorm_prim2d_point(ppu_context*);
void motorstorm_prim2d_rect(ppu_context*);
void motorstorm_prim2d_scissor(ppu_context*);
void motorstorm_prim2d_corners(ppu_context*);

extern "C" thread_local void (*g_trampoline_fn)(void*);
thread_local void (*g_trampoline_fn)(void*) = nullptr;
static std::vector<std::uint8_t> memory(0x10200000);
extern "C" std::uint8_t* vm_base;
std::uint8_t* vm_base = memory.data();
static float host_aspect;   // what the renderer says
extern "C" float rsx_d3d12_picture_aspect(void) { return host_aspect; }

namespace {
enum : std::uint32_t { MANAGER_AT = 0x10138D50, MANAGER = 0x4000, INTERFACE = 0x5000, MUD = 0x6000, A = 0x7000, B = 0x7010, STACK = 0x90000 };
int bad;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d at %g: %s\n", __LINE__, double(host_aspect), #x); ++bad; } } while (0)
bool near(double a, double b) { return std::fabs(a - b) < 2e-6; }

void put(std::uint32_t a, std::uint32_t v) { for (int i = 0; i < 4; ++i) memory[a + i] = std::uint8_t(v >> (24 - 8 * i)); }
std::uint32_t get(std::uint32_t a) { return std::uint32_t(memory[a]) << 24 | std::uint32_t(memory[a + 1]) << 16 | std::uint32_t(memory[a + 2]) << 8 | memory[a + 3]; }
void putf(std::uint32_t a, float v) { std::uint32_t w; std::memcpy(&w, &v, 4); put(a, w); }
float getf(std::uint32_t a) { const std::uint32_t w = get(a); float v; std::memcpy(&v, &w, 4); return v; }
void put4(std::uint32_t a, float x, float y, float z = 0, float w = 1) { putf(a, x); putf(a + 4, y); putf(a + 8, z); putf(a + 12, w); }

float tv = 16.0f / 9.0f;              // what the game reads from the console
struct Box { float x0, y0, x1, y1; } box;
float window[4], corner[4];
int points, rects;

ppu_context context(std::uint32_t object, std::uint32_t first = 0, std::uint32_t second = 0) {
    ppu_context c{};
    c.gpr[1] = STACK;
    c.gpr[3] = object;
    c.gpr[4] = first;
    c.gpr[5] = second;
    return c;
}
void rect_end(void* p) {              // the last part of DrawRect comes by way of a tail call
    ppu_context c = *static_cast<ppu_context*>(p);
    c.gpr[4] = std::uint32_t(c.gpr[1]) - 0x20;
    motorstorm_prim2d_point(&c);
    box = {getf(std::uint32_t(c.gpr[1]) - 0x40), getf(std::uint32_t(c.gpr[1]) - 0x3C), getf(std::uint32_t(c.gpr[1]) - 0x20), getf(std::uint32_t(c.gpr[1]) - 0x1C)};
}
void corners_end(void* p) {
    const ppu_context* c = static_cast<ppu_context*>(p);
    for (int i = 0; i < 4; ++i) corner[i] = getf(std::uint32_t(c->gpr[4 + i]));
}

float point(std::uint32_t prim, float x, float y = 90) {
    put4(A, x, y, 0.25f, 0.5f);
    ppu_context c = context(prim, A);
    motorstorm_prim2d_point(&c);
    CHECK(near(getf(A + 4), y / 360.0 - 1) && getf(A + 8) == 0.25f && getf(A + 12) == 0.5f);
    return getf(A);
}
Box rect(std::uint32_t prim, float x0, float x1) {
    put4(A, x0, 10);
    put4(B, x1, 20);
    ppu_context c = context(prim, A, B);
    motorstorm_prim2d_rect(&c);
    CHECK(!g_trampoline_fn && getf(A) == x0 && getf(B) == x1);
    return box;
}
void scissor(std::uint32_t prim, float x, float y, float w, float h) {
    ppu_context c = context(prim);
    c.fpr[1] = x; c.fpr[2] = y; c.fpr[3] = w; c.fpr[4] = h;
    motorstorm_prim2d_scissor(&c);
}
}  // namespace

// The functions of the game.
void game_original_sys_aspect_ratio(ppu_context* c) { c->fpr[1] = tv; }
void game_original_prim2d_point(ppu_context* c) {
    const std::uint32_t prim = std::uint32_t(c->gpr[3]), p = std::uint32_t(c->gpr[4]);
    ++points;
    putf(p, (getf(p) * getf(prim + 0x44) - 0.5f) * 2);
    putf(p + 4, (getf(p + 4) * getf(prim + 0x48) - 0.5f) * 2);
    c->gpr[3] = c->gpr[4] = 0xDEAD;
}
void game_original_prim2d_rect(ppu_context* c) {
    const std::uint32_t prim = std::uint32_t(c->gpr[3]), a = std::uint32_t(c->gpr[4]), b = std::uint32_t(c->gpr[5]), sp = std::uint32_t(c->gpr[1]);
    ++rects;
    put4(sp - 0x40, getf(a), getf(a + 4));
    put4(sp - 0x20, getf(b) + 1, getf(b + 4) + 1);   // the last pixel is a part of the box
    c->gpr[4] = sp - 0x40;
    motorstorm_prim2d_point(c);                      // calls inside the game reach the module too
    c->gpr[3] = prim;
    g_trampoline_fn = rect_end;
}
void game_original_prim2d_scissor(ppu_context* c) { for (int i = 0; i < 4; ++i) window[i] = float(c->fpr[1 + i]); }
void game_original_prim2d_corners(ppu_context*) { g_trampoline_fn = corners_end; }

int main() {
    put(MANAGER_AT, MANAGER);
    put(MANAGER + 0x18, INTERFACE);
    put(0x18, INTERFACE);                            // nobody may look behind an empty pointer
    for (const std::uint32_t prim : {INTERFACE, MUD}) { putf(prim + 0x44, 1.0f / 1280); putf(prim + 0x48, 1.0f / 720); }
    for (const float aspect : {0.0f, 4.0f / 3.0f, 1.6f, 43.0f / 18.0f, 32.0f / 9.0f}) {   // 0: the picture has the shape of the game
        host_aspect = aspect;
        const bool wide = aspect > 1.8f;
        const double k = wide ? 16.0 / 9.0 / aspect : 1.0;
        // The camera: the shape of the picture, or what the console says.
        for (const float set : {16.0f / 9.0f, 4.0f / 3.0f}) {
            tv = set;
            ppu_context c = context(0);
            motorstorm_sys_aspect_ratio(&c);
            CHECK(float(c.fpr[1]) == (aspect > 0 ? aspect : set));
        }
        // Points of the interface: in the middle of the picture. Points in a texture (the mud) stay.
        CHECK(near(point(INTERFACE, 640), 0) && near(point(INTERFACE, 0), -k) && near(point(INTERFACE, 1280), k) && near(point(INTERFACE, 960), k / 2));
        CHECK(near(point(MUD, 0), -1) && near(point(MUD, 960), 0.5));
        put(MANAGER_AT, 0);
        CHECK(near(point(INTERFACE, 0), -1));        // before the game has its manager
        put(MANAGER_AT, MANAGER);
        // Boxes: one over the whole width stays whole.
        Box b = rect(INTERFACE, 0, 1279);
        CHECK(near(b.x0, -1) && near(b.x1, 1) && near(b.y0, 10 / 360.0 - 1) && near(b.y1, 21 / 360.0 - 1));
        CHECK(near(point(INTERFACE, 0), -k));        // and the next one is a normal one
        b = rect(INTERFACE, -20, 1300);
        CHECK(near(b.x0, -20 / 640.0 - 1) && near(b.x1, 1301 / 640.0 - 1));
        b = rect(INTERFACE, 0, 319);
        CHECK(near(b.x0, -k) && near(b.x1, -k / 2));
        b = rect(INTERFACE, 960, 1279);
        CHECK(near(b.x0, k / 2) && near(b.x1, k));
        b = rect(MUD, 0, 319);
        CHECK(near(b.x0, -1) && near(b.x1, -0.5));
        // The window for the texts: open stays open.
        scissor(INTERFACE, 0, 0, 1280, 720);
        CHECK(window[0] == 0 && window[1] == 0 && window[2] == 1280 && window[3] == 720);
        scissor(INTERFACE, 320, 11, 640, 22);
        CHECK(std::fabs(window[0] - (640 - 320 * k)) < 1e-3 && window[1] == 11 && std::fabs(window[2] - 640 * k) < 1e-3 && window[3] == 22);
        scissor(INTERFACE, 0, 0, 640, 720);
        CHECK(std::fabs(window[0] - (640 - 640 * k)) < 1e-3 && std::fabs(window[2] - 640 * k) < 1e-3);
        scissor(MUD, 320, 11, 640, 22);
        CHECK(window[0] == 320 && window[2] == 640);
        // A video: its corners, and the memory of the caller as before.
        const float x[4] = {1, 1, -1, -1};
        ppu_context c = context(MUD);
        for (int i = 0; i < 4; ++i) { put4(0x7100 + 16 * i, x[i], i & 1 ? 1.0f : -1.0f); c.gpr[4 + i] = 0x7100u + 16 * i; }
        motorstorm_prim2d_corners(&c);
        if (!wide && g_trampoline_fn) { const auto next = g_trampoline_fn; g_trampoline_fn = nullptr; next(&c); }   // the caller completes it
        CHECK(!g_trampoline_fn);
        for (int i = 0; i < 4; ++i) CHECK(near(corner[i], x[i] * k) && getf(0x7100 + 16 * i) == x[i]);
    }
    CHECK(rects == 25 && points == 5 * (6 + 1 + 1 + 10));
    if (bad) return 1;
    std::puts("picture shape: passed");
    return 0;
}

// The mud and dust on the camera lens keep the pace of the console at each frame rate.
//
// CameraSplats::Update (0x1E1B28) makes them older by one step per call. A spot of
// dust lives 150 calls (0x1DE9AC, 0x1E1DE4), the amount of mud falls by 0.007 per
// call (0x1E1BC0), the picture of the mud runs and fades once per call, and a call
// takes at most 4 new spots of mud (0x1DEA04). MotorStormRender::viewRenderWorld
// calls it once per frame: 30 times per second on the console. At 130 frames per
// second a full lens was clean after 1 second instead of 4.3 seconds.
//
// The hook calls the game function 30 times per second, on the clock of the
// real-time timer of the game (T3 of GlobalVars, stepped in ClientHandler::updateInput
// 0x456E3C), which also runs while the race is paused, as the frames of the console
// did. Between two steps the pictures of the mud stay, and draw_dust draws the dust again.
// The function takes the movement of the camera from its last call, so a call covers
// the time since then. A camera cut (r4 = 1) empties the lens and always runs.
//
// A frame of 1/30 s or more runs the function each time, so a game at 30 frames per
// second does what it did. MS_SCREEN_MUD=0, or MS_FRAME_TIME=0, runs it each frame.
// MS_SCREEN_MUD_LOG=1 prints the steps of each second of that timer: [screen-mud] steps=<n> ms=<n>.
// Guest addresses are those of the debug ELF.
#include "ppu_recomp.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

void game_original_camera_splats_update(ppu_context*);
extern "C" uint8_t* vm_base;

namespace {
constexpr std::uint32_t kGlobalVars = 0x10138E40;   // g_pGlobalVars
constexpr std::uint32_t kRealTime = 0x98;           // T3 (+0x90): its time in microseconds
constexpr std::int64_t kTick = 33333;               // a frame of the console
constexpr std::int64_t kSlack = 2000;               // the frames of a game at 30 per second are not all equal
constexpr std::int64_t kLogUs = 1000000;            // a line of the log each second of the timer

bool enabled() {
    static const bool value = [] {
        const char* mode = std::getenv("MS_SCREEN_MUD");
        if (mode && std::strcmp(mode, "0") && std::strcmp(mode, "1"))
            throw std::runtime_error("MS_SCREEN_MUD must be 0 or 1");
        const char* base = std::getenv("MS_FRAME_TIME");
        return !(mode && !std::strcmp(mode, "0")) && !(base && !std::strcmp(base, "0"));
    }();
    return value;
}

// MS_SCREEN_MUD_LOG=1 prints the steps of the lens once per second of the real-time timer.
bool logged() {
    static const bool value = [] {
        const char* mode = std::getenv("MS_SCREEN_MUD_LOG");
        if (mode && std::strcmp(mode, "0") && std::strcmp(mode, "1"))
            throw std::runtime_error("MS_SCREEN_MUD_LOG must be 0 or 1");
        return mode && !std::strcmp(mode, "1");
    }();
    return value;
}

std::uint32_t word(std::uint32_t address) {
    const std::uint8_t* p = vm_base + address;
    return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3];
}

// One lens exists, and one thread draws it.
struct Lens {
    std::uint32_t object = 0;
    std::int64_t time = 0; // of the last frame
    std::int64_t owed = 0; // the time that has no step yet
} lens;

// True when this frame is a step of the lens.
bool step(std::uint32_t object, bool cut, std::int64_t now) {
    const std::int64_t passed = now - lens.time;
    lens.time = now;
    if (cut || object != lens.object || passed < 0) {
        lens.object = object;
        lens.owed = 0;
        return true;
    }
    lens.owed += passed;
    if (lens.owed < kTick - kSlack) return false;
    lens.owed -= kTick;
    if (lens.owed > kTick) lens.owed = 0; // a frame of the console that took longer was one step too
    return true;
}

// The steps of the lens in one second of the timer, as a line in the log. The hook runs once
// per frame, so the line comes while the race draws. With the hook off (MS_SCREEN_MUD=0) each
// frame is a step, and the line shows the frames per second.
void report(std::int64_t now, bool stepped) {
    static bool running = false;
    static std::int64_t start = 0;
    static unsigned steps = 0;
    if (!running || now < start) { // the timer starts again
        running = true;
        start = now;
        steps = 0;
    }
    steps += stepped;
    if (now - start < kLogUs) return;
    std::fprintf(stderr, "[screen-mud] steps=%u ms=%lld\n", steps, static_cast<long long>((now - start) / 1000));
    start = now;
    steps = 0;
}

// The parts of CameraSplats that a frame between two steps needs.
constexpr std::uint32_t kMudView = 0x20, kPictureView = 0x24, kMotionView = 0x30; // renderer::View
constexpr std::uint32_t kDust = 0x68, kDustBytes = 0x1C, kDustSpots = 12, kDustLife = 0x10;
constexpr std::uint32_t kWaiting = 0x228;    // spots of mud that the next step draws
constexpr std::uint32_t kLensBytes = 0x29C;  // the object up to the amount of mud (0x298)
constexpr std::uint32_t kViewClears = 0x274; // View: RenderStart clears its target

// A frame between two steps. The mud has pictures of its own that stay. But the spots of
// dust lie in the small picture of the particles, which the game draws anew in each frame:
// drawn in the steps only, they flicker. So the game function draws them again, as old as
// they are. Nothing else may happen: its two passes of the mud go to the 8 x 8 target of
// the camera motion, which each step fills first, and the object gets back what it held.
void draw_dust(ppu_context* context) {
    const std::uint32_t object = std::uint32_t(context->gpr[3]);
    bool dust = false;
    for (std::uint32_t i = 0; i < kDustSpots; ++i) dust |= word(object + kDust + i * kDustBytes + kDustLife) != 0;
    if (!dust) return;
    std::uint8_t kept[kLensBytes], clears[4];
    std::uint8_t* const at = vm_base + object;
    std::uint8_t* const motion = vm_base + word(object + kMotionView) + kViewClears;
    std::memcpy(kept, at, sizeof kept);
    std::memcpy(clears, motion, sizeof clears);
    std::memcpy(at + kMudView, at + kMotionView, 4);
    std::memcpy(at + kPictureView, at + kMotionView, 4);
    std::memset(at + kWaiting, 0, 4);
    game_original_camera_splats_update(context);
    std::memcpy(at, kept, sizeof kept);
    std::memcpy(motion, clears, sizeof clears);
}
}

void motorstorm_camera_splats_update(ppu_context* context) {
    const bool on = enabled(), logging = logged();
    if (on || logging) {
        const std::uint32_t globals = word(kGlobalVars);
        if (globals) {
            const std::int64_t now = std::int64_t(std::uint64_t(word(globals + kRealTime)) << 32 | word(globals + kRealTime + 4));
            if (on && !step(std::uint32_t(context->gpr[3]), context->gpr[4] != 0, now)) {
                if (logging) report(now, false);
                draw_dust(context);
                return;
            }
            if (logging) report(now, true);
        }
    }
    game_original_camera_splats_update(context);
}

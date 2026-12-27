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
// did. Between two calls the lens keeps its pictures: only this function draws them.
// The function takes the movement of the camera from its last call, so a call covers
// the time since then. A camera cut (r4 = 1) empties the lens and always runs.
//
// A frame of 1/30 s or more runs the function each time, so a game at 30 frames per
// second does what it did. MS_SCREEN_MUD=0, or MS_FRAME_TIME=0, runs it each frame.
// Guest addresses are those of the debug ELF.
#include "ppu_recomp.h"
#include "console_pace.h"
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

void game_original_camera_splats_update(ppu_context*);

namespace {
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

// One lens exists, and one thread draws it.
struct {
    std::uint32_t object = 0;
    console_pace::Pace pace;
} lens;
}

void motorstorm_camera_splats_update(ppu_context* context) {
    std::int64_t now;
    if (enabled() && console_pace::real_time(now)) {
        const std::uint32_t object = static_cast<std::uint32_t>(context->gpr[3]);
        const bool cut = context->gpr[4] != 0, restart = cut || object != lens.object;
        lens.object = object;
        if (!lens.pace.step(restart, now)) return;
    }
    game_original_camera_splats_update(context);
}

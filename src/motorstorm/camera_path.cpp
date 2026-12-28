// MS_CAMERA_PATH_TIME=1: a camera on a path keeps the speed of the console.
//
// CameraSystem::Update (0x217168) adds 1 to the place on the path in each call and has no
// time in it: 30 places per second on the console, 60 at 60 frames per second. So the
// flight over the track before a race is over in half the time. The game blends between
// two places, so a part of a place is valid.
//
// hkCamLocator::GetLocationAndOrientation (0x202404) reads the place right after the update
// moved it. The hook writes the place for the time of the frame there: by the last step of
// the race (race_clock.h), and by the real-time timer of the game (T3) while the race
// stands still. A step of 1/30 s keeps the place of the game, and no step is longer than
// that. Guest addresses are those of the debug ELF.
#include "race_clock.h"

void game_original_camera_location(ppu_context*);

namespace {
bool enabled() {
    static const bool value = race_clock::setting("MS_CAMERA_PATH_TIME");
    return value;
}

constexpr std::uint32_t kOnPath = 2, kPlace = 0x20;   // hkCamLocator: the mode at +0, the place on the path
constexpr std::uint32_t kRealTime = 0x98;             // GlobalVars: T3 (+0x90), its time in microseconds

double real_time() {
    const std::uint32_t globals = vm_read32(race_clock::kGlobalVars);
    return globals ? static_cast<double>(vm_read64(globals + kRealTime)) * 1e-6 : 0.0;
}

struct Camera {
    std::uint32_t locator = 0;
    float place = 0;       // that the last call gave
    double seconds = 0;    // of the last call
};
// The camera system has two: the place of the camera and the place that it looks at.
Camera cameras[2];         // the main thread only
unsigned next = 0;
Camera& camera_of(std::uint32_t locator) {
    for (Camera& camera : cameras)
        if (camera.locator == locator) return camera;
    return cameras[next++ % 2];
}
}  // namespace

void motorstorm_camera_location(ppu_context* context) {
    const auto locator = static_cast<std::uint32_t>(context->gpr[3]);
    if (enabled() && locator && vm_read32(locator) == kOnPath) {
        Camera& camera = camera_of(locator);
        const float moved = race_clock::read_float(locator + kPlace);
        const double frames = race_clock::frames(0.0), now = real_time();
        float place = moved;
        // Only a step of exactly 1 is one of the update: the first place of a path, a cut
        // and a camera at rest stay.
        if (camera.locator == locator && moved == camera.place + 1.0f)
            place = camera.place + static_cast<float>(std::clamp(frames > 0 ? frames : (now - camera.seconds) / race_clock::kFrame, 0.0, 1.0));
        camera = {locator, place, now};
        if (place != moved) race_clock::write_float(locator + kPlace, place);
    }
    game_original_camera_location(context);
}

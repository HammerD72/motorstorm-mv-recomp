// MS_CAMERA_SHAKE_TIME=1: the camera shakes at the speed of the console.
//
// CameraShake::Update (0x1DDF7C) runs once per frame and has no time in it. Each call
// moves four phases by a fixed angle, takes 0.3 of the way from the strength to the
// impact, and lets the impact and the daze of a crash decay. At 60 frames per second the
// camera shakes twice as fast as on the console, and for half as long.
//
// The hook gives each of these numbers the change that the last step of the race holds
// (race_clock.h). A step of 1/30 s runs the game function as it is, so a game at 30
// frames per second does what it did. Guest addresses are those of the debug ELF.
#include "race_clock.h"

void game_original_camera_shake(ppu_context*);

namespace {
bool enabled() {
    static const bool value = race_clock::setting("MS_CAMERA_SHAKE_TIME");
    return value;
}

// CameraShake: four phases, their angles per call, the strength, the impact and the daze.
constexpr std::uint32_t kPhase = 0x14, kAngle = 0x34, kStrength = 0x44, kImpact = 0x48, kDaze = 0x4C;
constexpr double kKept = 0.7;                   // of the way from the strength to the impact, per call
constexpr std::uint32_t kFade = 0x10062060;     // g_impactDamping: 0.85 of the impact stays, per call
}  // namespace

void motorstorm_camera_shake(ppu_context* context) {
    using race_clock::read_float;
    using race_clock::write_float;
    const double frames = enabled() ? race_clock::frames() : 1.0;
    if (frames == 1.0) {
        game_original_camera_shake(context);
        return;
    }
    const auto self = static_cast<std::uint32_t>(context->gpr[3]);
    float phase[4];
    for (std::uint32_t i = 0; i < 4; ++i) phase[i] = read_float(self + kPhase + 4 * i);
    const double strength = read_float(self + kStrength), impact = read_float(self + kImpact), daze = read_float(self + kDaze);
    // The strength follows an impact that fades: after n calls of the game it holds
    // kKept^n of itself and the sum of n parts of the impact. That sum has a closed form
    // for any n. The function moves the strength first and then shakes with it, so it gets
    // the strength that makes its result the one for this step.
    const double fade = read_float(kFade), kept = std::pow(kKept, frames);
    const double wanted = strength * kept + impact * (1.0 - kKept) * (std::pow(fade, frames) - kept) / (fade - kKept);
    const auto given = static_cast<float>((wanted - (1.0 - kKept) * impact) / kKept);
    write_float(self + kStrength, given);
    game_original_camera_shake(context);
    // A camera without a vehicle returns before it reads the strength or moves a phase.
    if (read_float(self + kStrength) == given) write_float(self + kStrength, static_cast<float>(strength));
    for (std::uint32_t i = 0; i < 4; ++i)
        if (read_float(self + kPhase + 4 * i) != phase[i])
            write_float(self + kPhase + 4 * i, static_cast<float>(phase[i] + frames * read_float(self + kAngle + 4 * i)));
    const double impact_after = read_float(self + kImpact), daze_after = read_float(self + kDaze);
    if (impact > 0 && impact_after > 0) write_float(self + kImpact, static_cast<float>(impact * std::pow(impact_after / impact, frames)));
    if (daze > daze_after) write_float(self + kDaze, static_cast<float>(std::max(0.0, daze - frames * (daze - daze_after))));
}

// Numbers that the game uses once per frame, for the time of the frame.
//
// Some functions of the game move a value by a fixed amount, or by a fixed part of the
// way that is left, in each call. The console called them 30 times per second, and at a
// higher frame rate the values moved too fast. A wrapper gives such a function its
// numbers for this frame and puts the old ones back: an amount becomes amount x f, a
// part becomes 1 - (1 - part)^f. f is the step of the real-time timer of the game (T3)
// in frames of the console, at most 1, so a game at 30 frames per second does what it
// did. The functions run in each frame.
//
//  - OsdSystemEntity::Update (0x4C1D50), GuiSystemComponent::UpdateAnims (0x4875F0): the
//    animations of the HUD take 1/60 s per call from a time mode that no timer has in a
//    race. The digits of the countdown, FINAL LAP and RACE OVER were gone too soon. The
//    brightness of FINAL LAP goes up by 0.08 and down by 0.8.
//  - CameraSystem::PivotCamera (0x1F1A30): the look to the side with the right stick
//    takes 0.2 of the way.
//  - CameraSystem::UpdateVehicleViewerCamera (0x20447C): the camera of the vehicle
//    choice takes 0.1, 0.05 or 0.01 of the way.
//  - ToneMapSetup::PassSetup (0x7400B0): the eye gets used to light and dark by a part
//    that the track gives, 0.2 for most.
//  - Character::UpdateDrivingState (0x2328EC): the hold of a rider rises by 10 in the
//    air and falls by 20 on the ground.
//  - VehicleComponent::UpdateContinualEffects (0x32BA58): the wind pushes a loose part
//    with 0.1 of the speed of its vehicle. In a pause the pushes added up: none then.
//  - MotorStormRender::audioUpdate (0x271168): the engine of the player comes back by
//    0.0125 after a boost, the wheels of the others fade by 0.1.
//  - VehicleSoundParams::Evaluate (0x8B4318): the engine of a bike or an ATV of the
//    player loses 0.005 in the air.
//  - AudioCallbacks::OnAudioPostUpdate (0x453588): a scraping sound fades by 0.05.
//
// And the other way round: the explosion of a vehicle makes its particles in one frame,
// rate x step of them, so at 150 frames per second only a fifth came out.
//  - ParticleEffects::Imp::Generate (0x3EE708) starts the four effects of
//    VehicleComponent::DoDeathExplosion, and ParticleSystem::Source (0x70EB78) gets
//    their rate / f, here with the step of the race (T1).
//
// MS_CONSOLE_FRAMES=0, or MS_FRAME_TIME=0, leaves all numbers alone. Guest addresses are
// those of the debug ELF. The game calls all of them on its main thread.
#include "ppu_recomp.h"
#include "console_pace.h"
#include <cmath>
#include <cstdint>
#include <initializer_list>

void game_original_osd_entity_update(ppu_context*);
void game_original_gui_anims_update(ppu_context*);
void game_original_pivot_camera(ppu_context*);
void game_original_vehicle_viewer_camera(ppu_context*);
void game_original_tone_map_setup(ppu_context*);
void game_original_driving_state(ppu_context*);
void game_original_continual_effects(ppu_context*);
void game_original_audio_update(ppu_context*);
void game_original_vehicle_sound(ppu_context*);
void game_original_contact_sound(ppu_context*);
void game_original_particle_generate(ppu_context*);
void game_original_particle_source(ppu_context*);

namespace {
using console_pace::load;
using console_pace::store;

enum Kind { amount, part };
struct Number { std::uint32_t at; Kind kind; };

// The numbers for this frame, until the end of the block.
class Numbers {
public:
    Numbers(double frames, std::initializer_list<Number> numbers) {
        if (frames == 1.0) return;
        for (const Number& number : numbers) {
            kept[count] = {number.at, load(number.at)};
            const double value = console_pace::load_float(number.at);
            console_pace::store_float(number.at, static_cast<float>(number.kind == amount ? value * frames : 1.0 - std::pow(1.0 - value, frames)));
            count++;
        }
    }
    ~Numbers() { while (count) { count--; store(kept[count].at, kept[count].bits); } }
    Numbers(const Numbers&) = delete;
    Numbers& operator=(const Numbers&) = delete;

private:
    struct { std::uint32_t at, bits; } kept[3];
    unsigned count = 0;
};

// The step of the time mode at g_pConfig + 8, which the animations of the HUD read. In
// the menus T1 has that mode. In a race it has the one at GlobalVars + 0.
constexpr std::uint32_t kConfig = 0x10138D48, kConfigMode = 8;
class HudStep {
public:
    explicit HudStep(double frames) {
        const std::uint32_t globals = load(console_pace::kGlobalVars), config = load(kConfig);
        if (frames == 1.0 || !config || load(globals + console_pace::kRaceMode) != globals) return;
        at = config + kConfigMode;
        kept = console_pace::load64(at);
        console_pace::store64(at, static_cast<std::uint64_t>(static_cast<double>(kept) * frames + 0.5));
    }
    ~HudStep() { if (at) console_pace::store64(at, kept); }
    HudStep(const HudStep&) = delete;
    HudStep& operator=(const HudStep&) = delete;

private:
    std::uint32_t at = 0;
    std::uint64_t kept = 0;
};

std::uint32_t object(const ppu_context* context) { return static_cast<std::uint32_t>(context->gpr[3]); }

double burst = 1.0; // on top of the rate of a particle source
}

void motorstorm_osd_entity_update(ppu_context* context) {
    const double frames = console_pace::frames();
    const HudStep step(frames);
    const Numbers numbers(frames, {{0xE8BAD4, amount}, {0xE8BAD8, amount}});
    game_original_osd_entity_update(context);
}
void motorstorm_gui_anims_update(ppu_context* context) {
    const HudStep step(console_pace::frames());
    game_original_gui_anims_update(context);
}
void motorstorm_pivot_camera(ppu_context* context) {
    const Numbers numbers(console_pace::frames(), {{object(context) + 0x6C8, part}});
    game_original_pivot_camera(context);
}
void motorstorm_vehicle_viewer_camera(ppu_context* context) {
    const Numbers numbers(console_pace::frames(), {{0xE8614C, part}, {0xE85EB0, part}, {0xE86154, part}});
    game_original_vehicle_viewer_camera(context);
}
void motorstorm_tone_map_setup(ppu_context* context) {
    const Numbers numbers(console_pace::frames(), {{load(object(context) + 8) + 0x190, part}}); // of PostEffectsInstance
    game_original_tone_map_setup(context);
}
void motorstorm_driving_state(ppu_context* context) {
    const Numbers numbers(console_pace::frames(), {{object(context) + 0x490, amount}, {object(context) + 0x494, amount}});
    game_original_driving_state(context);
}
void motorstorm_continual_effects(ppu_context* context) {
    const Numbers numbers(console_pace::enabled() && console_pace::paused() ? 0.0 : console_pace::frames(), {{0x10063CA8, amount}});
    game_original_continual_effects(context);
}
void motorstorm_audio_update(ppu_context* context) {
    const Numbers numbers(console_pace::frames(), {{0xE8762C, amount}, {0xE91278, amount}, {0xE9127C, amount}});
    game_original_audio_update(context);
}
void motorstorm_vehicle_sound(ppu_context* context) {
    const Numbers numbers(console_pace::frames(), {{0xE918A0, amount}});
    game_original_vehicle_sound(context);
}
void motorstorm_contact_sound(ppu_context* context) {
    const Numbers numbers(console_pace::frames(), {{0xE8B310, amount}});
    game_original_contact_sound(context);
}
void motorstorm_particle_generate(ppu_context* context) {
    // The fireball, the sparks, the flash and the glow. Nothing else starts these four.
    const std::int32_t effect = static_cast<std::int32_t>(context->gpr[4]);
    if (effect == 11 || effect == 13 || effect == 18 || effect == 20) burst = 1.0 / console_pace::race_frames();
    game_original_particle_generate(context);
    burst = 1.0;
}
void motorstorm_particle_source(ppu_context* context) {
    if (burst != 1.0) context->fpr[1] *= burst;
    game_original_particle_source(context);
}

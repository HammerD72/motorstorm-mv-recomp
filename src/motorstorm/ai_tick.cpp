// MS_AI_TICK=1: the AI drivers think once per frame of the console.
//
// AIRACEMANAGER::PreUpdate (0x157C8C) and Update (0x15CDDC) run once per frame, and much
// of their code has no time in it: the damping of the steering (FuzzyDriver_GetAction
// 0x72A20) uses the change of the error since the last call, the avoidance adds its force
// to the distance to the line in each call (DRIVER::GetAvoidanceForces 0x8265C), and the
// way back to the line is 0.994 per call. At 60 frames per second the drivers steer with
// half of the damping and dodge twice as fast.
//
// The hook runs the two functions once per 1/30 s of the race. Between two runs each
// vehicle keeps its inputs (VehicleComponent +0x40C), and Time::GetSeconds (0x67173C)
// gives the AI the time since its last run. A step of 1/30 s runs both in each frame, so a
// game at 30 frames per second does what it did. Guest addresses are those of the debug
// ELF.
#include "race_clock.h"

void game_original_ai_race_pre_update(ppu_context*);
void game_original_ai_race_update(ppu_context*);
void game_original_time_seconds(ppu_context*);

namespace {
bool enabled() {
    static const bool value = race_clock::setting("MS_AI_TICK");
    return value;
}

// PreUpdate runs on the thread of the AI or on the main thread, and Update later in the
// same frame on the main thread. The semaphores of the game order them.
struct Clock {
    double owed = 0;              // frames of the console since the last run
    std::uint64_t elapsed = 0;    // microseconds of the race of these frames
    std::uint64_t step = 0;       // of this run
    bool rests = false;           // this frame has no run
} ai;
// What GetSeconds gives this thread for T1. 0: no AI code runs in it.
thread_local std::uint64_t ai_step = 0;

void run(ppu_context* context, void (*original)(ppu_context*)) {
    ai_step = ai.step;
    original(context);
    ai_step = 0;
}

constexpr std::uint32_t kReset = 0x1EC - race_clock::kStep;   // GlobalVars + 0x1EC, from the step of T1: SELECT pressed
}  // namespace

void motorstorm_ai_race_pre_update(ppu_context* context) {
    if (!enabled()) {
        game_original_ai_race_pre_update(context);
        return;
    }
    const std::uint32_t address = race_clock::step_address();
    const std::uint64_t step = address ? vm_read64(address) : 0;
    ai.owed += race_clock::frames();
    ai.elapsed += step;
    // A frame without time (a pause) and a frame of the console run as in the game.
    ai.rests = step && ai.owed < 1.0 - 1e-6;
    if (ai.rests) return;
    ai.owed = std::clamp(step ? ai.owed - 1.0 : 0.0, 0.0, 1.0);
    ai.step = ai.elapsed;
    ai.elapsed = 0;
    run(context, game_original_ai_race_pre_update);
}

void motorstorm_ai_race_update(ppu_context* context) {
    if (!enabled()) {
        game_original_ai_race_update(context);
        return;
    }
    // The pad update writes 1 to GlobalVars + 0x1EC in the one frame of a press of SELECT,
    // and DRIVER::Update (0x85EEC) then puts the player back on the track. A press in a
    // frame without a run waits for the next run, also over a pause.
    static bool waits = false;   // the main thread only
    const std::uint32_t step = race_clock::step_address(), press = step ? step + kReset : 0;
    const bool pressed = press && vm_read8(press);
    if (ai.rests) {
        waits = waits || pressed;
        return;
    }
    const bool gives = waits && press && !pressed;
    waits = false;
    if (gives) vm_write8(press, 1);
    run(context, game_original_ai_race_update);
    if (gives) vm_write8(press, 0);
}

// Time::GetSeconds: microseconds to seconds, in the precision of the game.
void motorstorm_time_seconds(ppu_context* context) {
    if (ai_step && static_cast<std::uint32_t>(context->gpr[3]) == race_clock::step_address()) {
        context->fpr[1] = static_cast<float>(ai_step) * 1e-6f;
        return;
    }
    game_original_time_seconds(context);
}

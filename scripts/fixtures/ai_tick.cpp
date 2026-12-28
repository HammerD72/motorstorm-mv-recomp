// Fixture of scripts/check_ai_tick.py: one AI driver finds its line, and the player presses SELECT.
#include "ppu_recomp.h"

void motorstorm_ai_race_pre_update(ppu_context*);
void motorstorm_ai_race_update(ppu_context*);
void motorstorm_time_seconds(ppu_context*);

constexpr std::uint32_t kDriver = 0x40001000, kLine = 0x70, kSteer = 0x74, kLast = 0x78;   // the distance to the line, the steering, the last distance
constexpr std::uint32_t kT1 = race::kGlobals + 0x60, kOther = 0x40003000, kSelect = race::kGlobals + 0x1EC;
static std::uint64_t step_now = 0;

void game_original_time_seconds(ppu_context* context) {
    context->fpr[1] = context->gpr[3] == kT1 ? static_cast<float>(step_now) * 1e-6f : 7.0f;
}
static double seconds(std::uint32_t timer) {
    ppu_context context{};
    context.gpr[3] = timer;
    motorstorm_time_seconds(&context);
    return context.fpr[1];
}

static double thought = 0;          // the time that the AI saw
static unsigned pre_runs = 0, runs = 0, seen_presses = 0;
static bool other_timer = true;
void game_original_ai_race_pre_update(ppu_context*) {
    thought += seconds(kT1);
    other_timer = other_timer && seconds(kOther) == 7.0;
    ++pre_runs;
}
void game_original_ai_race_update(ppu_context* context) {   // the damping uses the change since the last run
    using race::get;
    const auto self = static_cast<std::uint32_t>(context->gpr[3]);
    const double error = get(self + kLine);
    race::put(self + kSteer, 4.0 * error + 72.0 * (error - get(self + kLast)));
    race::put(self + kLast, error);
    thought += seconds(kT1);
    ++runs;
    seen_presses += vm_read8(kSelect) != 0;
}
static void frame_of_ai() {
    ppu_context context{};
    context.gpr[3] = kDriver;
    motorstorm_ai_race_pre_update(&context);
    CHECK(near(seconds(kT1), static_cast<double>(step_now) * 1e-6, 1e-5));   // the rest of the game keeps its time
    context.gpr[3] = kDriver;
    motorstorm_ai_race_update(&context);
}

// The way of the vehicle while it finds its line: 6 s, and the largest distance after 2 s.
struct Drive {
    double speed = 0, swing = 0, race_time = 0, wall_time = 0;
    unsigned frames = 0, presses = 0;
};
template <class Think> static Drive drive(const std::string& rate, double slow, Think think) {
    using race::get;
    race::begin(slow);
    race::put(kDriver + kLine, 1.0);
    race::put(kDriver + kLast, 1.0);
    thought = 0;
    pre_runs = runs = seen_presses = 0;
    Drive d;
    race::run(rate, 6.0, slow, [&](unsigned i) {
        step_now = race::word(kT1 + 4);
        const double part = static_cast<double>(step_now) * 1e-6, wall = part / slow;
        const bool press = i % 23 == 4;              // the pad update: 1 in the frame of a press
        race::word(kSelect) = press ? 0x01000000 : 0;
        d.presses += press;
        d.speed -= get(kDriver + kSteer) * wall;     // the vehicle keeps the last steering
        race::put(kDriver + kLine, get(kDriver + kLine) + d.speed * wall);
        d.race_time += part;
        d.wall_time += wall;
        ++d.frames;
        if (d.wall_time > 2.0) d.swing = std::max(d.swing, std::fabs(static_cast<double>(get(kDriver + kLine))));
        think();
        CHECK(race::word(kSelect) == (press ? 0x01000000u : 0u));
    });
    return d;
}

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    const std::string rate = argv[1];
    const bool on = !std::strcmp(argv[2], "on");
    const Drive console = drive("30", 1.0, [] {      // the game itself at 30 frames per second
        ppu_context context{};
        context.gpr[3] = kDriver;
        game_original_ai_race_update(&context);
    });
    const bool behind = rate == "20" || rate == "15";   // the AI runs in each frame then
    for (const double slow : {1.0, 0.25}) {
        const Drive d = drive(rate, slow, frame_of_ai);
        CHECK(pre_runs == runs && other_timer);
        CHECK(on && !behind ? runs + 2 >= 180 && runs <= 181 : runs == d.frames);   // 6 s of the console
        CHECK(std::fabs(d.race_time - thought / 2) < 0.05);   // the AI saw the whole time, twice
        CHECK(seen_presses == d.presses || (seen_presses + 1 == d.presses && on));   // the last press may still wait
        // The driver finds the line as on the console. Without the hook it swings at a high rate.
        if (on && !behind) CHECK(d.swing < console.swing + 0.05);
        if (!on && rate == "175") CHECK(d.swing > console.swing + 0.2);
        // A pause: the AI runs in each frame, without time.
        const unsigned before = runs;
        thought = 0;
        step_now = 0;
        race::step(0);
        for (int i = 0; i < 5; ++i) frame_of_ai();
        CHECK(runs - before == 5 && thought < 0.08);
    }
    // A press in a frame without a run waits, also over a pause.
    if (on && rate == "175") {
        race::begin();
        race::step(33333);
        step_now = 33333;
        frame_of_ai();
        race::step(5714);
        step_now = 5714;
        frame_of_ai();                            // rests from here on
        const unsigned before = seen_presses;
        race::word(kSelect) = 0x01000000;
        frame_of_ai();
        race::word(kSelect) = 0;
        CHECK(seen_presses == before);
        race::step(0);
        step_now = 0;
        frame_of_ai();
        CHECK(seen_presses == before + 1 && race::word(kSelect) == 0);
        // SELECT is held: the press of a frame with a run stays what the pad update wrote.
        race::step(5714);
        step_now = 5714;
        race::word(kSelect) = 0x01000000;
        for (int i = 0; i < 9; ++i) {
            frame_of_ai();
            CHECK(race::word(kSelect) == 0x01000000);
        }
        CHECK(seen_presses == before + 2);
    }
    if (race::bad) return 1;
    std::puts("ai tick: passed");
    return 0;
}

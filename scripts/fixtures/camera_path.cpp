// Fixture of scripts/check_camera_path.py: two cameras on a path for 10 s, 300 frames of the console.
#include "ppu_recomp.h"

void motorstorm_camera_location(ppu_context*);

constexpr std::uint32_t kCamera = 0x40001000, kTarget = 0x40001100, kFixed = 0x40001200, kNew = 0x40001300;
constexpr std::uint32_t kT3 = race::kGlobals + 0x98;
static double seen = 0;
void game_original_camera_location(ppu_context* context) { seen = race::get(context->gpr[3] + 0x20); }

static double real = 100;             // seconds of T3
static void wait(double seconds) {
    real += seconds;
    const auto us = static_cast<std::uint64_t>(1e6 * real + 0.5);
    race::word(kT3) = static_cast<std::uint32_t>(us >> 32);
    race::word(kT3 + 4) = static_cast<std::uint32_t>(us);
}
static double locate(std::uint32_t camera, double by = 1) {   // the update of the game, and the read behind it
    race::put(camera + 0x20, race::get(camera + 0x20) + by);
    ppu_context context{};
    context.gpr[3] = camera;
    motorstorm_camera_location(&context);
    CHECK(seen == race::get(camera + 0x20));
    return seen;
}
static void start(std::uint32_t camera, std::uint32_t mode, double place) {
    race::word(camera) = mode;
    race::put(camera + 0x20, place);
    locate(camera, 0);
}

int main(int argc, char** argv) {
    using race::get;
    if (argc != 3) return 2;
    const std::string rate = argv[1];
    const bool on = !std::strcmp(argv[2], "on");
    // The race runs, in slow motion too, or it stands still.
    for (const auto& [slow, stands] : {std::pair{1.0, false}, std::pair{0.25, false}, std::pair{1.0, true}}) {
        const double pace = slow;
        const bool still = stands;
        race::begin(pace);
        wait(0);
        race::step(0);
        start(kCamera, 2, 5);
        start(kTarget, 2, 40);
        start(kFixed, 1, 7);
        unsigned calls = 0;
        double last = 5, largest = 0;
        race::run(rate, 10.0, pace, [&](unsigned) {
            wait(race::word(race::kGlobals + 0x64) * 1e-6 / pace);
            if (still) race::step(0);
            const double place = locate(kCamera);
            largest = std::max(largest, place - last);
            last = place;
            locate(kTarget);
            locate(kFixed);
            ++calls;
        });
        // No step is longer than the one of the game: below 30 frames per second the camera stays behind.
        const double way = !on ? calls : rate == "20" ? 200 : rate == "15" ? 150 : 300;
        CHECK(std::fabs(last - 5 - way) < 0.5 && std::fabs(get(kTarget + 0x20) - 40 - way) < 0.5);
        CHECK(largest <= 1.001 && get(kFixed + 0x20) == 7.0f + static_cast<float>(calls));   // another mode is not on a path
    }
    // At 30 frames per second each place is the one of the game.
    if (rate == "30" && on) {
        race::begin();
        race::step(33333);
        start(kCamera, 2, 9);
        for (int i = 1; i < 50; ++i) {
            wait(1.0 / 30.0);
            CHECK(locate(kCamera) == 9 + i);
        }
    }
    if (on) {
        race::begin();
        wait(0);
        race::step(0);
        start(kCamera, 2, 20);
        wait(3);
        CHECK(locate(kCamera) == 21);           // a stall is one step
        CHECK(locate(kCamera) == 21);           // a clock that stands still
        race::step(8000);
        wait(9);
        CHECK(near(locate(kCamera), 21.24, 1e-5));   // the race runs: its step counts
        CHECK(locate(kCamera, 100) == get(kCamera + 0x20) && seen > 121);   // a cut
        const double here = seen;
        CHECK(locate(kCamera, 0) == here);      // a camera at rest
        CHECK(locate(kCamera, -4) < here - 3.9);   // the start of another path
        start(kCamera, 2, 50);
        start(kTarget, 2, 50);
        start(kNew, 2, 51);                     // another camera, one place further than both
        CHECK(seen == 51);
    }
    if (race::bad) return 1;
    std::puts("camera path: passed");
    return 0;
}

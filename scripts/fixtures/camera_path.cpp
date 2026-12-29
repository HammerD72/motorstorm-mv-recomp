// Fixture of scripts/check_camera_path.py: two cameras on a path for 10 s, 300 frames of the console.
#include "ppu_recomp.h"
#include <stdexcept>

void motorstorm_camera_location(ppu_context*);

constexpr std::uint32_t kCamera = 0x40001000, kTarget = 0x40001100, kFixed = 0x40001200, kNew = 0x40001300, kNewTarget = 0x40001400;
constexpr std::uint32_t kT3 = race::kGlobals + 0x98;
constexpr std::uint32_t kSystem = 0x40002000;   // the camera system, with the mark of its time demo at +0x954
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
static void start(std::uint32_t camera, std::uint32_t mode, double place, std::uint32_t path = 0x40003000) {
    race::word(camera) = mode;
    race::word(camera + 0x24) = path;
    race::put(camera + 0x20, place);
    locate(camera, 0);
}

// The log test counts only reads by the hook. The game reads the place separately.
static unsigned place_reads = 0;
static bool drop_write = false;
std::uint32_t path_read(std::uint64_t address) {
    if (address == kCamera + 0x20) ++place_reads;
    return vm_read32(address);
}
void path_write(std::uint64_t address, std::uint32_t value) {
    if (!drop_write) vm_write32(address, value);
}

static void log_steps(bool t1, const std::string& mode) {
    const unsigned reads = mode == "off" ? 0u : 1u;
    const unsigned proof = mode == "proof" ? 1u : 0u;
    race::begin();
    wait(0);
    start(kCamera, 2, 5);
    locate(kCamera);   // Both clocks stand still.
    race::step(t1 ? 33333 : 0);
    wait(0.033333);
    CHECK(locate(kCamera) == (reads ? 6 : 7));   // A whole step needs no correction.
    CHECK(place_reads == 3 * reads);

    race::step(t1 ? 25000 : 0);
    wait(0.0125);
    drop_write = true;
    CHECK(locate(kCamera) == (reads ? 7 : 8));
    CHECK(place_reads == 4 * reads + proof);
    drop_write = false;

    start(kCamera, 2, 10);
    wait(0.0125);
    CHECK(locate(kCamera) == (reads ? (t1 ? 10.75 : 10.375) : 11));
    CHECK(place_reads == 6 * reads + 2 * proof);
    wait(0.0125);
    locate(kCamera);   // A second correction needs no readback or log line.
    CHECK(place_reads == 7 * reads + 2 * proof);
}

int main(int argc, char** argv) {
    using race::get;
    if (argc == 4) {   // a wrong value of the switch: its message is the third argument
        bool rejected = false;
        try {
            ppu_context context{};
            context.gpr[3] = kCamera;
            motorstorm_camera_location(&context);
        } catch (const std::runtime_error& error) {
            rejected = !std::strcmp(error.what(), argv[3]);
        }
        CHECK(rejected);
        if (race::bad) return 1;
        std::puts("camera path: passed");
        return 0;
    }
    if (argc != 3) return 2;
    const std::string rate = argv[1];
    if (rate == "T1" || rate == "T3") {
        log_steps(rate == "T1", argv[2]);
        return race::bad ? 1 : 0;
    }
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
        for (unsigned step : {33333u, 0u}) {
            race::step(step);
            start(kCamera, 2, 9);
            for (int i = 1; i < 50; ++i) {
                wait(1.0 / 30.0);
                CHECK(locate(kCamera) == 9 + i);
            }
        }
        wait(0.033332);
        CHECK(locate(kCamera) < 59);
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
        start(kNewTarget, 2, 70);               // two new cameras take the places of the two old ones
        for (int i = 1; i < 4; ++i) CHECK(near(locate(kNew), 51 + 0.24 * i, 1e-5) && near(locate(kNewTarget), 70 + 0.24 * i, 1e-5));
        start(kCamera, 2, 60);
        start(kCamera, 2, 61, 0x40003100);      // another path in the same camera, one place further
        CHECK(seen == 61);
        start(kCamera, 0, 61);                  // a camera without a path in between
        start(kCamera, 2, 62, 0x40003100);
        CHECK(seen == 62);
    }
    // The time demo of the game: a table with one entry for each place of the path, and one time per frame.
    for (const std::uint32_t demo : {1u, 2u}) {
        constexpr unsigned kPlaces = 40;
        race::begin();
        race::word(0x10138E20) = kSystem;
        wait(0);
        start(kCamera, 2, 0);
        start(kTarget, 2, 0);
        race::word(kSystem + 0x954) = demo;
        unsigned entries = 0;
        race::run(rate, 10.0, 1.0, [&](unsigned) {
            if (get(kCamera + 0x20) >= kPlaces) return;
            wait(race::word(race::kGlobals + 0x64) * 1e-6);
            locate(kCamera);
            locate(kTarget);
            CHECK(get(kTarget + 0x20) == get(kCamera + 0x20) && ++entries <= kPlaces);
        });
        CHECK(entries == kPlaces);
        // After the demo the clock counts again, from the place where the camera is.
        race::word(kSystem + 0x954) = 0;
        race::step(8000);
        const double here = locate(kCamera, 0);
        CHECK(near(locate(kCamera), here + (on ? 0.24 : 1.0), 1e-5));
    }
    if (race::bad) return 1;
    std::puts("camera path: passed");
    return 0;
}

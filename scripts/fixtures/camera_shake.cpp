// Fixture of scripts/check_camera_shake.py: the shake of a camera for 0.4 s, 12 frames of the console.
#include "ppu_recomp.h"
#include <stdexcept>

void motorstorm_camera_shake(ppu_context*);

constexpr std::uint32_t kShake = 0x40001500, kConsole = 0x40001800, kFade = 0x10062060, kDrop = 0x1006205C;
static bool vehicle = true;
static unsigned original_calls;

// A wave of the shake: one value for a phase.
static float wave(float phase) { return std::cos(phase); }

// CameraShake::Update without its polynomial: +4 gets the strength that it shakes with,
// and +8 gets the waves at two phases as they are before the call.
void game_original_camera_shake(ppu_context* context) {
    using race::get;
    using race::put;
    const auto self = static_cast<std::uint32_t>(context->gpr[3]);
    ++original_calls;
    context->gpr[4] = self;
    if (!vehicle) return;
    race::word(self + 0x50) &= 0x00FFFFFFu;   // the game clears the impact flag
    put(self + 0x44, 0.7f * get(self + 0x44) + 0.3f * get(self + 0x48));
    put(self + 4, get(self + 0x44));
    put(self + 8, get(self + 0x44) * wave(get(self + 0x18)) * wave(get(self + 0x20)));
    for (unsigned i = 0; i < 16; i += 4) put(self + 0x14 + i, get(self + 0x14 + i) + get(self + 0x34 + i));
    put(self + 0x48, get(self + 0x48) * get(kFade));
    put(self + 0x4C, std::max(0.0f, get(self + 0x4C) - get(kDrop)));
}

static void shake() {
    ppu_context context{};
    context.gpr[3] = kShake;
    const unsigned before = original_calls;
    motorstorm_camera_shake(&context);
    CHECK(original_calls == before + 1);
    CHECK(context.gpr[4] == kShake);
}
static void crash(double slow, double fade = 0.85) {   // an impact of 100 and a daze of 60 at the start
    race::begin(slow);
    race::put(kFade, fade);
    race::put(kDrop, 0.8);
    for (unsigned i = 0; i < 4; ++i) race::put(kShake + 0x34 + 4 * i, 0.5 + i);
    race::put(kShake + 0x48, 100.0);
    race::put(kShake + 0x4C, 60.0);
}
// The same crash on the object of the hook and on a second object: the console shakes that one.
// The angles keep the two waves of +8 away from zero for the steps of the test.
static void crash_pair(double slow, double daze) {
    static const double angles[4] = {0.2, 0.3, 0.4, 0.7};
    crash(slow);
    for (const std::uint32_t object : {kShake, kConsole}) {
        for (unsigned i = 0; i < 4; ++i) race::put(object + 0x34 + 4 * i, angles[i]);
        race::put(object + 0x48, 100.0);
        race::put(object + 0x4C, daze);
    }
}
static void console_shakes(int calls) {
    ppu_context game{};
    game.gpr[3] = kConsole;
    while (calls-- > 0) game_original_camera_shake(&game);
}
// The object of the hook and the object of the console agree: the picture (+4 and +8), the
// four phases, the strength, the impact and the daze.
static void agrees() {
    using race::get;
    CHECK(near(get(kShake + 4), get(kConsole + 4), 1e-6) && near(get(kShake + 8), get(kConsole + 8), 1e-6));   // the picture is the last sample of the step
    for (unsigned i = 0; i < 4; ++i) CHECK(near(get(kShake + 0x14 + 4 * i), get(kConsole + 0x14 + 4 * i), 1e-6));
    CHECK(near(get(kShake + 0x44), get(kConsole + 0x44), 1e-6) && near(get(kShake + 0x48), get(kConsole + 0x48), 1e-6));
    CHECK(near(get(kShake + 0x4C), get(kConsole + 0x4C), 1e-6) && get(kShake + 0x4C) >= 0.0f);   // the daze ends where the console ends it
}

int main(int argc, char** argv) {
    using race::get;
    if (argc == 4) {
        bool rejected = false;
        try {
            shake();
        } catch (const std::runtime_error& error) {
            rejected = !std::strcmp(error.what(), argv[3]);
        }
        CHECK(rejected);
        if (race::bad) return 1;
        std::puts("camera shake: passed");
        return 0;
    }
    if (argc != 3) return 2;
    const std::string rate = argv[1];
    const bool on = !std::strcmp(argv[2], "on");
    crash(1.0);
    ppu_context game{};
    game.gpr[3] = kShake;
    for (int i = 0; i < 12; ++i) game_original_camera_shake(&game);
    const double console = get(kShake + 0x44);   // the strength follows an impact that fades
    for (const double slow : {1.0, 0.25}) {   // the slow motion of a crash shakes per frame of the console too
        crash(slow);
        unsigned calls = 0;
        race::run(rate, 0.4, slow, [&](unsigned) { shake(); ++calls; });
        const double steps = on ? 12.0 : calls;
        for (unsigned i = 0; i < 4; ++i) CHECK(near(get(kShake + 0x14 + 4 * i), steps * (0.5 + i)));
        CHECK(near(get(kShake + 0x48), 100.0 * std::pow(0.85, steps), 3e-3));
        CHECK(near(get(kShake + 0x4C), 60.0 - 0.8 * steps));
        CHECK(get(kShake + 4) == get(kShake + 0x44));   // the shake of this frame used the strength that stays
        if (on) CHECK(near(get(kShake + 0x44), console, 3e-3));
    }
    // An impact that stays, and one that the game sets anew before each call. The step then
    // counts on a fade that does not come, which moves the strength by less than a tenth.
    for (const double fade : {1.0, 0.85}) {
        crash(1.0, fade);
        race::run(rate, 0.2, 1.0, [&](unsigned) {
            race::put(kShake + 0x48, 100.0);
            shake();
        });
        if (on) CHECK(near(get(kShake + 0x44), 100.0 * (1.0 - std::pow(0.7, 6.0)), fade < 1 ? 0.1 : 2e-3));
    }
    // At 30 frames per second the numbers are the ones of the game, bit by bit.
    if (rate == "30" || !on) {
        crash(1.0);
        race::step(on ? 33333 : 5700);
        const unsigned stores = race::stores;
        shake();
        CHECK(race::stores == stores);              // the module itself writes nothing then
        const auto mine = race::words;
        crash(1.0);
        race::step(on ? 33333 : 5700);
        game_original_camera_shake(&game);
        CHECK(race::words == mine);
    }
    // A stall of 2 s counts as three frames.
    crash(1.0);
    race::step(2000000);
    shake();
    if (on) CHECK(near(get(kShake + 0x18), 3 * 1.5));
    // At quarter speed 100000 us of T1 spans twelve console frames before the limit.
    crash(0.25);
    race::step(100000);
    shake();
    const float slow_phase = get(kShake + 0x18);
    CHECK(slow_phase == (on ? 4.5f : 1.5f));
    // A pause keeps the last picture even if a new impact arrives before the next step.
    crash(1.0);
    race::step(5700);
    shake();
    race::word(kShake + 0x50) = 0x01000000u;
    race::put(kShake + 0x4C, 1e-8);
    race::step(0);
    const auto paused = race::words;
    for (int i = 0; i < 3; ++i) {
        shake();
        if (on) {
            CHECK(get(kShake + 0x4C) == 1e-8f);
            CHECK(race::words == paused);
        } else {
            CHECK(get(kShake + 0x4C) == 0.0f);
        }
    }
    // A camera without a vehicle keeps everything, even on a moving step.
    vehicle = false;
    for (const unsigned us : {0u, 5700u}) {
        race::step(us);
        const auto before = race::words;
        for (int i = 0; i < 3; ++i) shake();
        CHECK(race::words == before);
    }
    vehicle = true;
    race::step(5700);
    shake();
    CHECK(get(kShake + 0x4C) == 0.0f && vm_read8(kShake + 0x50) == 0);
    // The picture is the last sample of the step of the console, and the parts of the drop of
    // the daze sum to the drop of the step. The object of the console is the reference.
    for (const double start : {60.0, 2.0, 0.8, 0.4}) {
        // Three frames of the console in one picture: one call ends where three calls of the console end.
        for (const double slow : {1.0, 0.25}) {
            crash_pair(slow, start);
            race::step(100000);
            shake();
            console_shakes(3);
            if (on) agrees();
        }
        // Two half steps make one frame of the console. Slow motion of 0.3 makes 5000 us half a frame.
        crash_pair(0.3, start);
        race::step(5000);
        shake();
        race::step(5000);
        shake();
        console_shakes(1);
        if (on) agrees();
        // A daze that the console uses up ends at zero, not at a rest above zero.
        if (on && start <= 0.8) CHECK(get(kShake + 0x4C) == 0.0f);
    }
    if (on) {
        // Only the impact fades. The strength given to the game rounds to 49.
        crash_pair(0.75, 0.0);
        for (const std::uint32_t object : {kShake, kConsole}) {
            for (unsigned i = 0; i < 4; ++i) {
                race::put(object + 0x14 + 4 * i, 0.0);
                race::put(object + 0x34 + 4 * i, 0.0);
            }
            race::put(object + 0x44, 53.5);
            race::put(object + 0x48, 49.0);
        }
        race::step(50000);
        vehicle = false;
        const auto without_vehicle = race::words;
        shake();
        CHECK(race::words == without_vehicle);
        vehicle = true;
        shake();
        console_shakes(2);
        const float faded_impact = get(kShake + 0x48);
        CHECK(near(faded_impact, get(kConsole + 0x48), 1e-6));
        agrees();

        // At this speed 0.4f lasts exactly 12500 us. Keep the last full microsecond.
        for (const float start : {0.4f, 0.8f}) {
            for (const unsigned us : {12498u, 12499u, 12500u}) {
                crash_pair(0.75, start);
                race::step(us);
                shake();
                const double expected = (start == 0.4f ? 12500u : 25000u) - us;
                const float daze_left = get(kShake + 0x4C);
                CHECK(std::fabs(daze_left - expected * 0.8f / 25000.0) < 1e-7);
                if (expected == 0) CHECK(daze_left == 0.0f);

                if (start != 0.4f) continue;
                crash_pair(0.75, start);
                race::step(6250);
                shake();
                race::step(us - 6250);
                shake();
                const float split_left = get(kShake + 0x4C);
                CHECK(std::fabs(split_left - daze_left) < 1e-7);
                if (expected == 0) CHECK(split_left == 0.0f);
            }
        }

        // One float below 0.4f leaves less than a microsecond, even after the split.
        crash_pair(0.75, std::nextafter(0.4f, 0.0f));
        race::step(6250);
        shake();
        race::step(6249);
        shake();
        CHECK(get(kShake + 0x4C) == 0.0f);

        // A 33333 us step runs the original once. Its two parts must also use up the daze.
        crash_pair(1.0, 0.8);
        race::step(16666);
        shake();
        CHECK(near(get(kShake + 0x4C), 0.400016, 1e-6));
        race::step(16667);
        shake();
        console_shakes(1);
        const float split_daze = get(kShake + 0x4C);
        CHECK(split_daze == 0.0f && split_daze == get(kConsole + 0x4C));

        // One microsecond less still leaves daze. A pause must not use up a small remainder.
        crash_pair(1.0, 0.8);
        race::step(16666);
        shake();
        shake();
        const float short_daze = get(kShake + 0x4C);
        CHECK(near(short_daze, 0.000032, 0.01));
        race::put(kShake + 0x4C, 0.000008);
        race::step(0);
        shake();
        const float paused_daze = get(kShake + 0x4C);
        CHECK(paused_daze == 0.000008f);

        // The clock treats both single steps as one frame. Only the split steps
        // use the daze cutoff, which must keep a full missing microsecond.
        for (const double slow : {0.2, 0.25}) {
            const unsigned full = static_cast<unsigned>(33333 * slow);
            for (const unsigned missing : {0u, 1u}) {
                crash_pair(slow, 0.8);
                race::step(full - missing);
                const unsigned stores_before = race::stores;
                shake();
                CHECK(race::stores == stores_before);
                console_shakes(1);
                agrees();

                crash_pair(slow, 0.8);
                race::step(full / 2);
                shake();
                race::step(full - full / 2 - missing);
                shake();
                console_shakes(1);
                const float slow_daze = get(kShake + 0x4C);
                if (missing) {
                    CHECK(slow_daze > 0.0f);
                } else {
                    CHECK(slow_daze == 0.0f && slow_daze == get(kConsole + 0x4C));
                }
            }
        }

        // Rounding up on each half step can leave daze after all 75 drops.
        crash(0.3);
        race::step(5000);
        for (int i = 0; i < 150; ++i) shake();
        const float final_daze = get(kShake + 0x4C);
        CHECK(final_daze == 0.0f);
    }
    if (race::bad) return 1;
    std::puts("camera shake: passed");
    return 0;
}

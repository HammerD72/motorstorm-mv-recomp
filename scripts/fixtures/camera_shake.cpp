// Fixture of scripts/check_camera_shake.py: the shake of a camera for 0.4 s, 12 frames of the console.
#include "ppu_recomp.h"

void motorstorm_camera_shake(ppu_context*);

constexpr std::uint32_t kShake = 0x40001500, kFade = 0x10062060;
static bool vehicle = true;

// CameraShake::Update without its cosines: +4 gets the strength that it shakes with.
void game_original_camera_shake(ppu_context* context) {
    using race::get;
    using race::put;
    const auto self = static_cast<std::uint32_t>(context->gpr[3]);
    if (!vehicle) return;
    put(self + 0x44, 0.7f * get(self + 0x44) + 0.3f * get(self + 0x48));
    put(self + 4, get(self + 0x44));
    for (unsigned i = 0; i < 16; i += 4) put(self + 0x14 + i, get(self + 0x14 + i) + get(self + 0x34 + i));
    put(self + 0x48, get(self + 0x48) * get(kFade));
    put(self + 0x4C, std::max(0.0f, get(self + 0x4C) - 0.8f));
}

static void shake() {
    ppu_context context{};
    context.gpr[3] = kShake;
    motorstorm_camera_shake(&context);
}
static void crash(double slow, double fade = 0.85) {   // an impact of 100 and a daze of 60 at the start
    race::begin(slow);
    race::put(kFade, fade);
    for (unsigned i = 0; i < 4; ++i) race::put(kShake + 0x34 + 4 * i, 0.5 + i);
    race::put(kShake + 0x48, 100.0);
    race::put(kShake + 0x4C, 60.0);
}

int main(int argc, char** argv) {
    using race::get;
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
    // A pause moves no phase, and a camera without a vehicle keeps everything.
    crash(1.0);
    race::step(5700);
    shake();
    race::step(0);
    const float phase = get(kShake + 0x18), impact = get(kShake + 0x48);
    shake();
    if (on) CHECK(get(kShake + 0x18) == phase && get(kShake + 0x48) == impact);
    vehicle = false;
    race::step(5700);
    const auto before = race::words;
    for (int i = 0; i < 3; ++i) shake();
    CHECK(race::words == before);
    if (race::bad) return 1;
    std::puts("camera shake: passed");
    return 0;
}

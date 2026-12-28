// Fixture of scripts/check_rider_lean.py: a rider leans to a new side for 0.4 s, 12 frames of the console.
#include "ppu_recomp.h"

void motorstorm_steer_weights(ppu_context*);

constexpr std::uint32_t kRider = 0x40001000, kAnimation = 0x40002000;
static float wanted[2] = {0.6f, 0.0f};

// Character::UpdateSteerWeights: the animations get the result. It changes the registers of its caller.
void game_original_steer_weights(ppu_context* context) {
    using race::get;
    using race::put;
    const auto self = static_cast<std::uint32_t>(context->gpr[3]);
    const float part = race::word(self + 0x368) == 1 ? 0.065f : 0.05f;
    for (unsigned i = 0; i < 2; ++i) {
        const float old = get(self + 0x32C + 4 * i);
        put(self + 0x32C + 4 * i, part * (wanted[i] - old) + old);
        put(kAnimation + 4 * i, get(self + 0x32C + 4 * i));
    }
    for (int r = 3; r <= 12; ++r) context->gpr[r] = 0;
}
static void lean() {
    ppu_context context{};
    context.gpr[3] = kRider;
    motorstorm_steer_weights(&context);
    CHECK(context.gpr[3] == 0);
}
static void sit(std::uint32_t kind, double slow = 1.0) {
    race::begin(slow);
    race::word(kRider + 0x368) = kind;
    race::put(kRider + 0x32C, -0.4);
    race::put(kRider + 0x330, 0.8);
}

int main(int argc, char** argv) {
    using race::get;
    if (argc != 3) return 2;
    const std::string rate = argv[1];
    const bool on = !std::strcmp(argv[2], "on");
    for (const std::uint32_t kind : {1u, 0u, 2u})
        for (const double slow : {1.0, 0.25}) {
            sit(kind, slow);
            unsigned calls = 0;
            race::run(rate, 0.4, slow, [&](unsigned) { lean(); ++calls; });
            const double kept = std::pow(kind == 1 ? 0.935 : 0.95, on ? 12.0 : calls);
            CHECK(near(get(kRider + 0x32C), 0.6 - 1.0 * kept, 2e-3) && near(get(kRider + 0x330), 0.8 * kept, 2e-3));
            CHECK(get(kAnimation) == get(kRider + 0x32C) && get(kAnimation + 4) == get(kRider + 0x330));
        }
    // At 30 frames per second the numbers are the ones of the game, bit by bit.
    sit(1);
    race::step(on ? 33333 : 5700);
    const unsigned stores = race::stores;
    lean();
    CHECK(race::stores == stores);              // the module itself writes nothing then
    const float mine[2] = {get(kRider + 0x32C), get(kRider + 0x330)};
    sit(1);
    ppu_context context{};
    context.gpr[3] = kRider;
    game_original_steer_weights(&context);
    CHECK(get(kRider + 0x32C) == mine[0] && get(kRider + 0x330) == mine[1]);
    // A stall of 2 s counts as three frames.
    sit(1);
    race::step(2000000);
    lean();
    if (on) CHECK(near(get(kRider + 0x32C), 0.6 - std::pow(0.935, 3.0), 2e-3));
    // A pause does not move the rider.
    race::step(0);
    const float held = get(kRider + 0x32C);
    lean();
    if (on) CHECK(near(get(kRider + 0x32C), held, 1e-6));
    if (race::bad) return 1;
    std::puts("rider lean: passed");
    return 0;
}

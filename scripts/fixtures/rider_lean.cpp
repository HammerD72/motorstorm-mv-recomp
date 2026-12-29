// Fixture of scripts/check_rider_lean.py: a rider leans to a new side for 0.4 s, 12 frames of the console.
#include "ppu_recomp.h"
#include <stdexcept>

void motorstorm_steer_weights(ppu_context*);

constexpr std::uint32_t kRider = 0x40001000, kAnimation = 0x40002000, kPoseByte = 0x344;
static float wanted[2] = {0.6f, 0.0f};

// Count every original call and every animation write. Keep both poses for comparison.
static struct {
    unsigned calls;
    unsigned writes[2];
    float pose[2][2];
} trace;

// Character::UpdateSteerWeights: the animations get the result, and a byte says that a pose has
// weight (the game tests both weights against exact zero). It changes the registers of its caller.
void game_original_steer_weights(ppu_context* context) {
    using race::get;
    using race::put;
    const auto self = static_cast<std::uint32_t>(context->gpr[3]);
    ++trace.calls;
    CHECK(self == kRider);
    const float part = race::word(self + 0x368) == 1 ? 0.065f : 0.05f;
    for (unsigned i = 0; i < 2; ++i) {
        const float old = get(self + 0x32C + 4 * i);
        put(self + 0x32C + 4 * i, part * (wanted[i] - old) + old);
        put(kAnimation + 4 * i, get(self + 0x32C + 4 * i));
        const unsigned write = trace.writes[i]++;
        if (write < 2) trace.pose[write][i] = get(kAnimation + 4 * i);
    }
    race::word(self + kPoseByte) = (get(self + 0x32C) != 0.0f || get(self + 0x330) != 0.0f) ? 0x01000000u : 0u;
    for (int r = 3; r <= 12; ++r) context->gpr[r] = 0;
}
// The byte of the pose of the rider, at +0x344.
static std::uint8_t pose_byte() { return static_cast<std::uint8_t>(race::word(kRider + kPoseByte) >> 24); }
static ppu_context lean() {
    trace = {};
    ppu_context context{};
    context.gpr[3] = kRider;
    motorstorm_steer_weights(&context);
    return context;
}
static void sit(std::uint32_t kind, double slow = 1.0) {
    race::begin(slow);
    race::word(kRider + 0x368) = kind;
    race::put(kRider + 0x32C, -0.4);
    race::put(kRider + 0x330, 0.8);
}

// Change sides during a pause. The first call on resume shows a full step.
// The second call sends the pose for the elapsed time to both animations.
static void change_side(std::uint32_t kind, bool on) {
    using race::get;
    sit(kind);
    wanted[0] = 0.6f;
    wanted[1] = 0.0f;
    race::step(33333);
    lean();
    CHECK(trace.calls == 1 && trace.writes[0] == 1 && trace.writes[1] == 1);
    CHECK(trace.pose[0][0] == get(kRider + 0x32C) && trace.pose[0][1] == get(kRider + 0x330));
    wanted[0] = 0.0f;
    wanted[1] = 1.0f;
    race::step(0);
    const auto held = race::words;
    for (int i = 0; i < 3; ++i) {
        const auto paused = lean();
        const unsigned expected = on ? 0u : 1u;
        CHECK(trace.calls == expected && trace.writes[0] == expected && trace.writes[1] == expected);
        CHECK(paused.gpr[3] == (on ? kRider : 0));
        if (on) CHECK(race::words == held);
    }

    const float before[2] = {get(kRider + 0x32C), get(kRider + 0x330)};
    race::step(16667);
    CHECK(lean().gpr[3] == 0);
    const unsigned calls = on ? 2u : 1u;
    CHECK(trace.calls == calls);
    CHECK(trace.writes[0] == calls && trace.writes[1] == calls);
    const double part = kind == 1 ? 0.065 : 0.05;
    const double kept = std::pow(1.0 - part, 16667e-6 * 30.0);
    for (unsigned i = 0; i < 2; ++i) {
        const double full = before[i] + part * (wanted[i] - before[i]);
        CHECK(near(trace.pose[0][i], full, 1e-6));
        const double resumed = wanted[i] + (before[i] - wanted[i]) * kept;
        if (on) CHECK(near(trace.pose[1][i], resumed, 1e-6));
        CHECK(get(kAnimation + 4 * i) == trace.pose[calls - 1][i]);
        CHECK(get(kRider + 0x32C + 4 * i) == get(kAnimation + 4 * i));
    }
    CHECK(pose_byte() == 1);
}

int main(int argc, char** argv) {
    using race::get;
    if (argc == 4) {
        bool rejected = false;
        try {
            lean();
        } catch (const std::runtime_error& error) {
            rejected = !std::strcmp(error.what(), argv[3]);
        }
        CHECK(rejected);
        if (race::bad) return 1;
        std::puts("rider lean: passed");
        return 0;
    }
    if (argc != 3) return 2;
    const std::string rate = argv[1];
    const bool on = !std::strcmp(argv[2], "on");
    for (const std::uint32_t kind : {1u, 0u, 2u})
        for (const double slow : {1.0, 0.25}) {
            sit(kind, slow);
            unsigned frames = 0;
            race::run(rate, 0.4, slow, [&](unsigned) { CHECK(lean().gpr[3] == 0); ++frames; });
            const double kept = std::pow(kind == 1 ? 0.935 : 0.95, on ? 12.0 : frames);
            CHECK(near(get(kRider + 0x32C), 0.6 - 1.0 * kept, 2e-3) && near(get(kRider + 0x330), 0.8 * kept, 2e-3));
            CHECK(get(kAnimation) == get(kRider + 0x32C) && get(kAnimation + 4) == get(kRider + 0x330));
        }
    // At 30 frames per second the numbers are the ones of the game, bit by bit.
    sit(1);
    race::step(on ? 33333 : 5700);
    const unsigned stores = race::stores;
    const ppu_context one = lean();
    CHECK(race::stores == stores && one.gpr[3] == 0);   // the module itself writes nothing then
    const float mine[2] = {get(kRider + 0x32C), get(kRider + 0x330)};
    sit(1);
    ppu_context context{};
    context.gpr[3] = kRider;
    game_original_steer_weights(&context);
    CHECK(get(kRider + 0x32C) == mine[0] && get(kRider + 0x330) == mine[1]);
    // A stall of 2 s counts as three frames.
    sit(1);
    race::step(2000000);
    CHECK(lean().gpr[3] == 0);
    if (on) CHECK(near(get(kRider + 0x32C), 0.6 - std::pow(0.935, 3.0), 2e-3));
    // At quarter speed 100000 us of T1 would give twelve frames without the limit.
    // The animation must get the same weights as after three console updates.
    for (const std::uint32_t kind : {0u, 1u}) {
        sit(kind, 0.25);
        race::step(100000);
        lean();
        const double kept = std::pow(kind == 1 ? 0.935 : 0.95, on ? 3.0 : 1.0);
        const float slow_lean = get(kAnimation);
        CHECK(near(slow_lean, 0.6 - kept, 1e-6));
        CHECK(near(get(kAnimation + 4), 0.8 * kept, 1e-6));
    }
    // A pause does not move the rider.
    race::step(0);
    const float held = get(kRider + 0x32C);
    lean();
    if (on) CHECK(near(get(kRider + 0x32C), held, 1e-6));
    // A step of zero time keeps the pose exactly. The rider has no weight on either side and
    // a new lean arrives. The game function would move the weights and set the byte of the
    // pose; the hook does not run it, so the weights, the byte and the pose of the animations
    // stay as they were, bit by bit.
    sit(0);                                        // blend 0.05
    race::put(kRider + 0x32C, 0.0);
    race::put(kRider + 0x330, 0.0);
    wanted[0] = 0.0f;                              // no lean before the step
    context = ppu_context{};
    context.gpr[3] = kRider;
    game_original_steer_weights(&context);
    CHECK(pose_byte() == 0);                        // a rider at rest has no pose byte
    wanted[0] = 1.0f;                              // the new lean
    race::step(0);
    CHECK(lean().gpr[3] == (on ? kRider : 0));     // with the switch on the game function does not run
    CHECK(trace.calls == (on ? 0u : 1u));
    if (on) {
        CHECK(get(kRider + 0x32C) == 0.0f && get(kRider + 0x330) == 0.0f);   // both weights stay at zero
        CHECK(pose_byte() == 0);                                              // the byte of the pose does not change
        CHECK(get(kAnimation) == 0.0f && get(kAnimation + 4) == 0.0f);        // the animations get the pose that stays
    }
    for (const std::uint32_t kind : {0u, 1u}) change_side(kind, on);
    if (race::bad) return 1;
    std::puts("rider lean: passed");
    return 0;
}

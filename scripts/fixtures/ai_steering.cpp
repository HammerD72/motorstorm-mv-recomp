// Fixture of scripts/check_ai_steering.py: three AI drivers find their line, dodge and come back, 6 s of a race.
#include "ppu_recomp.h"
#include <stdexcept>

void motorstorm_ai_action(ppu_context*);
void motorstorm_ai_avoidance(ppu_context*);
void motorstorm_ai_driver_update(ppu_context*);

using race::get;
using race::put;
constexpr std::uint32_t kDriver = 0x40004000, kSize = 0x400, kDistance = 0x70, kSteer = 0x80, kControl = 0x38C;
constexpr std::uint32_t kPlace = 0x40003000, kKept = 0xE8351C;
static unsigned actions = 0, avoidances = 0, updates = 0;

// FuzzyDriver_GetAction: the error is the sideways place of the target, with the other sign.
static float action(std::uint32_t place, std::uint32_t control) {
    const float error = -get(place), change = error - get(control), bend = change - get(control + 4);
    put(control, error);
    put(control + 4, change);
    return get(control + 8) * error + get(control + 12) * change + get(control + 16) * bend;
}
void game_original_ai_action(ppu_context* context) {
    ++actions;
    put(context->gpr[10], action(static_cast<std::uint32_t>(context->gpr[3]), static_cast<std::uint32_t>(context->gpr[7])));
}
static double push = 0;   // of the vehicles beside it
void game_original_ai_avoidance(ppu_context* context) {
    ++avoidances;
    put(context->gpr[3] + kDistance, get(context->gpr[3] + kDistance) + push);
}
// DRIVER::Update: the forces, the way back to the line, and the way to the target.
static double beside[64] = {}, speed[64] = {};   // the place of the vehicles beside the line
struct GuestJump {};
static bool jump = false;
void game_original_ai_driver_update(ppu_context* context) {
    if (jump) throw GuestJump{};
    ++updates;
    const auto self = static_cast<std::uint32_t>(context->gpr[3]);
    const unsigned number = (self - kDriver) / kSize;
    if (push != 0) motorstorm_ai_avoidance(context);
    put(self + kDistance, get(self + kDistance) * get(kKept));
    put(kPlace, beside[number] - get(self + kDistance));
    ppu_context inner{};
    inner.gpr[3] = kPlace;
    inner.gpr[7] = self + kControl;
    inner.gpr[10] = self + kSteer;
    motorstorm_ai_action(&inner);
}
static void update(unsigned number) {
    ppu_context context{};
    context.gpr[3] = kDriver + number * kSize;
    motorstorm_ai_driver_update(&context);
    CHECK(get(kKept) == 0.994f);
}
static void begin(double pace) {
    race::begin(pace);
    put(kKept, 0.994);
    for (unsigned i = 0; i < 64; ++i) {
        const std::uint32_t control = kDriver + i * kSize + kControl;
        put(control, 0);
        put(control + 4, 0);
        put(control + 8, 4);
        put(control + 12, 72);
        put(control + 16, 12);
        beside[i] = 0.3 * (i + 1);
        speed[i] = 0;
    }
    push = 0;
}

// 6 s that hold a whole number of steps at 30 frames per second: 33333 us, or 8333 us in slow motion.
static double whole(double pace) { return pace == 1.0 ? 5.99994 : 5.99976; }

// The places of the three vehicles at each tenth of a second.
static std::vector<double> drive(const std::string& rate, double pace) {
    begin(pace);
    std::vector<double> places;
    double time = 0;
    actions = avoidances = updates = 0;
    unsigned calls = 0, pushed = 0;
    race::run(rate, whole(pace), pace, [&](unsigned) {
        const double wall = race::word(race::kGlobals + 0x64) * 1e-6 / pace;
        double before[3];
        for (unsigned i = 0; i < 3; ++i) {
            before[i] = beside[i];
            speed[i] -= -get(kDriver + i * kSize + kSteer) * wall;   // the vehicle keeps the last steering
            beside[i] += speed[i] * wall;
        }
        time += wall;
        push = time > 2.0 && time <= 3.0 ? 0.05 : 0.0;               // a vehicle beside it, for one second
        for (unsigned i = 0; i < 3; ++i) update(i);
        ++calls;
        pushed += push != 0;
        for (double at; (at = 0.1 * static_cast<double>(places.size() / 3 + 1)) <= time + 1e-9 && at < 5.95;)
            for (unsigned i = 0; i < 3; ++i) places.push_back(before[i] + (beside[i] - before[i]) * (1.0 - (time - at) / wall));
    });
    // Each function of the game runs once per call: the random numbers of the AI come when they did.
    CHECK(updates == 3 * calls && actions == 3 * calls && avoidances == 3 * pushed);
    return places;
}
static double apart(const std::vector<double>& a, const std::vector<double>& b, std::size_t from = 0) {
    double most = a.size() == b.size() && !a.empty() ? 0 : 1e9;
    for (std::size_t i = from; i < std::min(a.size(), b.size()); ++i) most = std::max(most, std::fabs(a[i] - b[i]));
    return most;
}

int main(int argc, char** argv) {
    if (argc == 4) {   // a wrong value of the switch: its message is the third argument
        bool rejected = false;
        try {
            ppu_context context{};
            context.gpr[3] = kDriver;
            motorstorm_ai_driver_update(&context);
        } catch (const std::runtime_error& error) {
            rejected = !std::strcmp(error.what(), argv[3]);
        }
        CHECK(rejected);
        if (race::bad) return 1;
        std::puts("ai steering: passed");
        return 0;
    }
    if (argc != 3) return 2;
    const std::string rate = argv[1];
    const bool on = !std::strcmp(argv[2], "on"), fast = rate != "30" && rate != "20" && rate != "15";
    const std::vector<double> console = drive("30", 1.0);
    for (const double pace : {1.0, 0.25}) {
        race::stores = 0;
        const double gap = apart(drive(rate, pace), console);
        // The error jumps at the start. That lasts one frame of the console, to the nearest call.
        if (on && fast) CHECK(gap < (rate == "uneven" ? 0.2 : 0.05) && race::stores != 0);
        if (!on && fast) CHECK(gap > (rate == "60" ? 0.2 : 0.4));
        if (!on || !fast) CHECK(race::stores == 0);        // the game itself: not one word is written
        if (rate == "30") CHECK(gap < 1e-3);
    }

    // The controllers of two bikes alone, in turn, with the weights of the game. One error grows evenly, the
    // other one faster and faster: the change and its change are those of a frame of the console.
    begin(1.0);
    const std::uint32_t even = kDriver + kControl, bent = even + kSize;
    for (const std::uint32_t control : {even, bent}) {
        put(control + 8, 4.2);
        put(control + 12, 20);
        put(control + 16, 40);
    }
    const auto steer = [](std::uint32_t control, double error) {
        put(kPlace, -error);
        ppu_context context{};
        context.gpr[3] = kPlace;
        context.gpr[7] = control;
        context.gpr[10] = kDriver + kSteer;
        motorstorm_ai_action(&context);
        return static_cast<double>(get(kDriver + kSteer));
    };
    double time = 0;                                       // in frames of the console
    race::run(rate, 1.0, 1.0, [&](unsigned) {
        time += race::word(race::kGlobals + 0x64) * 30e-6;
        const double straight = steer(even, 0.05 * time), curved = steer(bent, 0.002 * time * time);
        if (!on || !fast || time < 3.0) return;
        CHECK(near(straight, 4.2 * 0.05 * time + 20 * 0.05, 1e-3));
        if (rate == "1500") return;                        // more calls than the table holds
        CHECK(std::fabs(curved - (4.2 * 0.002 * time * time + 20 * 0.002 * (2 * time - 1) + 40 * 0.004)) < 0.03);
    });
    // A pause: no time, the same answer. Then the race goes on.
    const double here = 0.05 * time, last = steer(even, here);
    race::step(0);
    if (on) {
        const double held = steer(even, here);
        CHECK(near(steer(even, here), held, 1e-6) && near(held, last, 0.05));
        CHECK(near(get(even), here, 1e-5));
    }
    // Another race wrote the controller: the first answer is the one of the game.
    race::step(static_cast<std::uint64_t>(1e6 * race::frame(rate, 0)));
    put(even, 0.25);
    put(even + 4, 0);
    CHECK(near(steer(even, 1.0), 4.2 * 1.0 + 20 * 0.75 + 40 * 0.75, 1e-5));
    steer(even, 1.0);
    put(even + 4, 0.5);                                    // only the change is another one: the error grew by 0.5
    const double part = on ? std::min(1.0, 30 * race::frame(rate, 0)) : 1.0;
    CHECK(near(steer(even, 1.0), 4.2 * 1.0 + 20 * 0.5 * (1.0 - part) - 40 * 0.5 * part, 5e-3));
    // A reset writes two zeros, and the errors before it are gone. A call can leave two zeros as well: then the errors stay.
    // At 30 frames per second the numbers are those of the game to the last bit, and nothing is written.
    const auto word = [](std::uint32_t address) { return race::word(address); };
    const auto game = [&](std::uint32_t control, double error) {   // the game alone, on another control
        put(kPlace, -error);
        return static_cast<double>(action(kPlace, control));
    };
    const std::uint32_t alone = bent + kSize;
    for (const std::uint32_t micros : {16666u, 33333u, 0u}) {
        for (const bool reset : {true, false}) {
            for (const std::uint32_t control : {even, alone}) {
                put(control, 0);
                put(control + 4, 0);
                put(control + 8, 4.2);
                put(control + 12, 20);
                put(control + 16, 40);
            }
            race::step(16666);
            steer(even, 0.01);
            game(alone, 0.01);
            steer(even, 0.0);
            game(alone, 0.0);
            if (on) CHECK(word(even) == 0 && word(even + 4) == 0x80000000u);
            if (reset) for (const std::uint32_t control : {even, alone}) {
                put(control, 0);
                put(control + 4, 0);
            }
            race::step(micros);
            const double held = steer(even, 0.0), original = game(alone, 0.0);
            if (reset || !on) CHECK(held == original);
            else if (micros == 16666) CHECK(held < -0.9);  // the error of 0.01 was there one frame of the console ago
        }
    }
    // Two whole steps without an error leave two zeros of the game, of either sign. They can be those of a reset, and
    // the error before them is over: the next short step starts from them.
    for (const double zero : {0.0, -0.0}) {
        for (const double first : {1.0, 0.01}) {
            put(even, 0);
            put(even + 4, 0);
            race::step(first == 1.0 ? 33333 : 16667);
            steer(even, first);
            race::step(33333);
            steer(even, zero);
            steer(even, zero);
            CHECK(!(word(even) << 1) && !(word(even + 4) << 1));
            race::step(16667);
            CHECK(steer(even, 0.0) == 0.0);
        }
    }
    // The mark of a short step holds for zeros of either sign, and a reset after it is still a start.
    for (const double zero : {0.0, -0.0}) {
        for (const bool reset : {false, true}) {
            put(even, 0);
            put(even + 4, 0);
            race::step(16666);
            steer(even, 0.01);
            steer(even, zero);
            if (on) CHECK(word(even + 4) == 0x80000000u);
            if (reset) {
                put(even, 0);
                put(even + 4, 0);
            }
            const double answer = steer(even, 0.0);
            if (on) CHECK(reset ? answer == 0.0 : answer < -0.9);
        }
    }
    for (const double first : {0.75, 0.3, -1.7e-3}) {
        for (const std::uint32_t control : {even, alone}) {
            put(control, first);
            put(control + 4, 0.1);
        }
        race::step(33333);
        race::stores = 0;
        for (const double error : {0.75, 0.75, 0.1, 0.0, 0.0, 0.0, -0.2}) {
            const double hooked = steer(even, error);
            CHECK(hooked == game(alone, error));
            CHECK(word(even) == word(alone) && word(even + 4) == word(alone + 4));
        }
        CHECK(race::stores == 0);
    }
    // More drivers than places in the table: each is still served.
    for (int round = 0; round < 3; ++round)
        for (unsigned i = 0; i < 40; ++i) {
            const std::uint32_t other = kDriver + i * kSize + kControl;
            put(kPlace, -0.5 * (i + 1));
            ppu_context context{};
            context.gpr[3] = kPlace;
            context.gpr[7] = other;
            context.gpr[10] = kDriver + i * kSize + kSteer;
            motorstorm_ai_action(&context);
            CHECK(get(other) == 0.5f * static_cast<float>(i + 1));
        }
    // The avoidance in a pause, and before the game has its global variables.
    begin(1.0);
    push = 0.05;
    race::step(0);
    put(kDriver + kDistance, 1.0);
    update(0);
    CHECK(near(get(kDriver + kDistance), on ? 1.0 : 1.05 * 0.994, 1e-6));
    race::word(0x10138E40) = 0;
    update(0);
    CHECK(near(get(kDriver + kDistance), (on ? 1.05 : 1.05 * 0.994 + 0.05) * 0.994, 1e-6));
    // The game jumps out of the update: the number is the one of the game again.
    begin(1.0);
    race::step(8000);
    jump = true;
    bool caught = false;
    try {
        update(0);
    } catch (const GuestJump&) {
        caught = true;
    }
    CHECK(caught && get(kKept) == 0.994f);
    if (race::bad) return 1;
    std::puts("ai steering: passed");
    return 0;
}

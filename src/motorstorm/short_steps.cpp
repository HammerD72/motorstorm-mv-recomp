// Code of the game that assumes the 1/30 s frame of the console, at one physics
// step per frame of any length: the rider, the steering and the weight shift of
// a bike. Guest addresses are those of the debug ELF with TOC 0xE8A6C0.
#include "ppu_recomp.h"
#include "step_smooth.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

void game_original_rider_apply_ragdoll(ppu_context*);
void game_original_rider_fall(ppu_context*);
void game_original_bike_steering(ppu_context*);
void game_original_weight_shift(ppu_context*);
void game_original_time_mode_values(ppu_context*);

namespace {
// MS_RIDER_NEXT_STEP=1: Character::ApplyRagdoll 0x237FC4 takes the step of the
// next Havok entry in place of the step of this frame. The function predicts
// the seat (T + velocity of the vehicle x dt) and gives the bodies of the rider
// the velocity that reaches it in dt. The next Havok step applies that velocity
// for its own time, so dt has to be that time.
bool nextStep() {
    static const bool value = step_smooth::readSwitch("MS_RIDER_NEXT_STEP");
    return value;
}

// MS_RIDER_FALL_TIME=1: the fall test compares with the velocity 1/30 s ago.
// RagDollController::ShouldRagdollDie 0x240584 lets the rider fall when
// |velocity - velocity at the call before| x 30 is above a limit: the change
// per second at the 30 frames per second of the console. The 30 is a constant
// (900 under the root, 0x24060C); the function does not read its dt.
bool fallTime() {
    static const bool value = step_smooth::readSwitch("MS_RIDER_FALL_TIME");
    return value;
}

// MS_BIKE_FILTER_TIME=1: two filters of a bike keep their speed. Each runs once
// per half step of the vehicles and takes a fixed part of its new value, with no
// time in it. At 30 frames per second a half step is 1/60 s.
//
// - Steering::setBikeSteering 0x653AA8: steer = 0.9 x steer + 0.1 x wanted
//   (0x653C44, 0x653C5C and 0x653CDC). The time constant is 158 ms on the
//   console and 27 ms at 175 frames per second: the front wheel follows the
//   stick six times faster.
// - Weightshift::CalculateNewCMPos 0x656C00: pull = 0.8 x pull + 0.2 x force
//   (0x656C30). 75 ms on the console, 13 ms at 175 frames per second.
bool filterTime() {
    static const bool value = step_smooth::readSwitch("MS_BIKE_FILTER_TIME");
    return value;
}

// MS_RIDER_FALL_LOG=1: one [fall] line per fall, and one per second with the
// largest change of the second.
bool fallLog() {
    static const bool value = step_smooth::readSwitch("MS_RIDER_FALL_LOG");
    return value;
}

constexpr double consoleFrame = 1.0 / 30.0;
constexpr double consoleHalfStep = consoleFrame / 2;
constexpr std::uint32_t steerOffset = 0x14;     // Steering: the filtered steer
constexpr std::uint32_t pullOffset = 0x30;      // Weightshift: the filtered force
constexpr std::uint32_t forceOffset = 0x120;    // ChassisState: the mean force
constexpr std::uint32_t activeOffset = 0x8D;    // RagDollController: the test runs
constexpr std::uint32_t beforeOffset = 0x70;    // the velocity of the call before
constexpr std::uint32_t bodiesOffset = 0x14;    // hkRagdollInstance, bodies at +8
constexpr std::uint32_t velocityOffset = 0x180; // hkRigidBody: motion +0xA0, velocity +0xE0
constexpr std::uint32_t placeOffset = 0xE0;     // hkRigidBody: transform +0xB0, translation +0x30

struct Vector {
    float x = 0, y = 0, z = 0;
};

float readFloat(std::uint32_t address) {
    const std::uint32_t bits = vm_read32(address);
    float value = 0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

void writeFloat(std::uint32_t address, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    vm_write32(address, bits);
}

Vector readVector(std::uint32_t address) {
    return {readFloat(address), readFloat(address + 4), readFloat(address + 8)};
}

float distance(const Vector& a, const Vector& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}

bool same(const Vector& a, const Vector& b) { return !std::memcmp(&a, &b, sizeof(a)); }

// The velocities of one rider over the last 1/30 s.
struct Rider {
    static constexpr unsigned size = 64;
    std::uint32_t self = 0;
    unsigned count = 0, first = 0;
    double time[size] = {};
    Vector velocity[size];
    double now = 0;

    unsigned at(unsigned i) const { return (first + i) % size; }

    void start(const Vector& value) {
        count = 1;
        first = 0;
        now = 0;
        time[0] = 0;
        velocity[0] = value;
    }

    void add(double seconds, const Vector& value) {
        now += seconds;
        if (count == size) {
            first = at(1);
            --count;
        }
        time[at(count)] = now;
        velocity[at(count)] = value;
        ++count;
        // One sample at or before the start of the window stays.
        while (count > 2 && time[at(1)] <= now - consoleFrame) {
            first = at(1);
            --count;
        }
    }

    // The velocity `seconds` from now and 1/30 s before that.
    Vector before(double seconds) const {
        const double wanted = now + seconds - consoleFrame;
        if (wanted <= time[at(0)]) return velocity[at(0)];
        for (unsigned i = 1; i < count; ++i) {
            const double a = time[at(i - 1)], b = time[at(i)];
            if (wanted > b) continue;
            const float part = b > a ? static_cast<float>((wanted - a) / (b - a)) : 1.0f;
            const Vector &p = velocity[at(i - 1)], &q = velocity[at(i)];
            return {p.x + part * (q.x - p.x), p.y + part * (q.y - p.y), p.z + part * (q.z - p.z)};
        }
        return velocity[at(count - 1)];
    }
};

// The part of the old value that a filter keeps in a half step of `seconds`,
// when it keeps `part` in the half step of the console.
double keptPart(double part, double seconds) { return std::pow(part, seconds / consoleHalfStep); }

// A half step of the length of the console (30 frames per second, or a tick of
// 1/30 s) keeps the bytes of the game.
bool ownLength(double seconds) { return std::fabs(seconds - consoleHalfStep) < 1e-5; }

constexpr std::uint32_t rateOffset = 0x14;      // TimeMode: the time rate
constexpr double havokClamp = 0.050847456;      // HavokUpdate cuts a longer step

constexpr unsigned maxRiders = 32;
Rider& riderOf(std::uint32_t self) {
    static thread_local Rider riders[maxRiders];
    static thread_local unsigned used = 0, turn = 0;
    for (unsigned i = 0; i < used; ++i)
        if (riders[i].self == self) return riders[i];
    Rider& rider = riders[used < maxRiders ? used++ : turn++ % maxRiders];
    rider.self = self;
    rider.count = 0;
    return rider;
}

void logFall(std::uint32_t self, double dt, float limit, float change, float away, bool falls) {
    struct Line {
        std::uint32_t self = 0;
        double seconds = 0;
        float change = 0, away = 0;
        unsigned calls = 0;
    };
    static thread_local Line lines[maxRiders];
    Line* line = nullptr;
    for (Line& entry : lines)
        if (entry.self == self || !entry.self) {
            line = &entry;
            break;
        }
    if (!line) return;
    line->self = self;
    line->seconds += dt;
    line->change = std::max(line->change, change);
    line->away = std::max(line->away, away);
    ++line->calls;
    if (!falls && line->seconds < 1.0) return;
    std::fprintf(stderr, "[fall] rider=%08X %s calls=%u dt_ms=%.3f change=%.1f most=%.1f limit=%.1f away=%.3f\n", self,
                 falls ? "FALLS" : "rides", line->calls, dt * 1000.0, change, line->change, limit, line->away);
    *line = Line{};
    line->self = self;
}
} // namespace

void motorstorm_rider_apply_ragdoll(ppu_context* ctx) {
    const double step = step_smooth::nextStepSeconds();
    // A frame without a step (a pause) keeps its dt of 0.
    if (nextStep() && step > 0 && ctx->fpr[1] > 0) ctx->fpr[1] = static_cast<float>(step);
    game_original_rider_apply_ragdoll(ctx);
}

void motorstorm_rider_fall(ppu_context* ctx) {
    const auto self = static_cast<std::uint32_t>(ctx->gpr[3]);
    if ((!fallTime() && !fallLog()) || !vm_read8(self + activeOffset)) {
        game_original_rider_fall(ctx);
        return;
    }
    const std::uint32_t bodies = vm_read32(vm_read32(self + bodiesOffset) + 8);
    const Vector velocity = readVector(vm_read32(bodies + 4) + velocityOffset);
    const double dt = std::max(0.0, ctx->fpr[1]);
    const float limit = static_cast<float>(ctx->fpr[2]);
    const float away = distance(readVector(static_cast<std::uint32_t>(ctx->gpr[5]) + 0x30),
                                readVector(vm_read32(bodies) + placeOffset));
    if (fallTime()) {
        Rider& rider = riderOf(self);
        // The game sets the velocity of the call before after a reset and at the
        // start of a ride: the window starts there again.
        const Vector before = readVector(self + beforeOffset);
        if (!rider.count || !same(before, rider.velocity[rider.at(rider.count - 1)])) rider.start(before);
        const Vector past = rider.before(dt);
        writeFloat(self + beforeOffset, past.x);
        writeFloat(self + beforeOffset + 4, past.y);
        writeFloat(self + beforeOffset + 8, past.z);
        rider.add(dt, velocity);
    }
    const float change = 30.0f * distance(velocity, readVector(self + beforeOffset));
    game_original_rider_fall(ctx);
    if (fallLog()) logFall(self, dt, limit, change, away, static_cast<std::uint32_t>(ctx->gpr[3]) != 0);
}

void motorstorm_bike_steering(ppu_context* ctx) {
    const double half = ctx->fpr[2];
    if (!filterTime() || !(half > 0) || ownLength(half)) {
        game_original_bike_steering(ctx);
        return;
    }
    const std::uint32_t steer = static_cast<std::uint32_t>(ctx->gpr[3]) + steerOffset;
    const double before = readFloat(steer);
    game_original_bike_steering(ctx);
    constexpr double part = 0.9;
    const double wanted = (readFloat(steer) - part * before) / (1.0 - part);
    const double kept = keptPart(part, half);
    writeFloat(steer, static_cast<float>(kept * before + (1.0 - kept) * wanted));
}

void motorstorm_weight_shift(ppu_context* ctx) {
    const double half = ctx->fpr[1];
    if (filterTime() && half > 0 && !ownLength(half)) {
        // The function computes 0.8 x pull + 0.2 x force and then uses the
        // result. It gets the pull that makes this result the wanted one.
        constexpr double part = 0.8;
        const double kept = keptPart(part, half);
        const std::uint32_t pull = static_cast<std::uint32_t>(ctx->gpr[3]) + pullOffset;
        const std::uint32_t force = static_cast<std::uint32_t>(ctx->gpr[4]) + forceOffset;
        for (std::uint32_t i = 0; i < 12; i += 4) {
            const double wanted = kept * readFloat(pull + i) + (1.0 - kept) * readFloat(force + i);
            writeFloat(pull + i, static_cast<float>((wanted - (1.0 - part) * readFloat(force + i)) / part));
        }
    }
    game_original_weight_shift(ctx);
}

// TimeMode::updateValues 0x672CC8 runs at each change of the time rate and writes
// rate x 1/60 s to the fixed step (TimeMode + 0x00). frame_time.cpp keeps the step
// that it chose for this frame there, and Timer::Step reads it at the end of the
// frame. The slow motion of the death cam changes the rate in each frame of its
// first 0.5 s: at 175 frames per second the game ran three times too fast there.
void motorstorm_time_mode_values(ppu_context* ctx) {
    const auto mode = static_cast<std::uint32_t>(ctx->gpr[3]);
    game_original_time_mode_values(ctx);
    const step_smooth::ChosenStep& chosen = step_smooth::chosenStep();
    if (!chosen.mode || chosen.mode != mode) return;
    const auto stepUs = static_cast<std::int64_t>(readFloat(mode + rateOffset) * static_cast<float>(chosen.us));
    vm_write64(mode, static_cast<std::uint64_t>(stepUs));
    step_smooth::nextStepSeconds() = std::min(static_cast<double>(stepUs) * 1e-6, havokClamp);
}

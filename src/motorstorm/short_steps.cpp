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
void game_original_camera_shake(ppu_context*);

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

// MS_RIDER_FALL_TIME=1: the fall test compares the mean velocities of the chest
// in two periods of 1/30 s, as the console does with its frames.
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

// MS_CAMERA_SHAKE_TIME=1: the shake of the camera keeps its speed.
// CameraShake::Update 0x1DDF7C runs once per frame and has no time in it. Per
// call it moves four phases by a fixed angle, takes 0.3 of the distance to the
// wanted strength and lets the impact and the daze of a crash decay. At 175
// frames per second the camera shakes six times faster than on the console.
bool shakeTime() {
    static const bool value = step_smooth::readSwitch("MS_CAMERA_SHAKE_TIME");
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

// The way of the chest of one rider over the last two frames of the console. The
// velocity that the game reads is a command: the distance to the seat divided by
// the step. At a step of 5 ms a distance of 5 cm gives 10 m/s, at 33 ms 1.5 m/s,
// and the joints of the body do not let it move that far. The way is what the
// chest did.
struct Rider {
    static constexpr unsigned size = 256;
    std::uint32_t self = 0;
    unsigned count = 0, first = 0;
    double time[size] = {}, way[size][3] = {};
    double step = 0; // the step of the call before
    Vector start, last;

    unsigned at(unsigned i) const { return (first + i) % size; }

    void begin(const Vector& velocity, const Vector& place) {
        count = 1;
        first = 0;
        time[0] = 0;
        way[0][0] = place.x;
        way[0][1] = place.y;
        way[0][2] = place.z;
        start = velocity;
    }

    // The game put the rider at another place: no body moves at 300 m/s.
    bool jumped(const Vector& place) const {
        const double* from = way[at(count - 1)];
        return std::hypot(place.x - from[0], place.y - from[1], place.z - from[2]) > 1.0 + 300.0 * step;
    }

    void add(double seconds, const Vector& place) {
        if (count == size) {
            first = at(1);
            --count;
        }
        const unsigned from = at(count - 1), to = at(count);
        time[to] = time[from] + seconds;
        way[to][0] = place.x;
        way[to][1] = place.y;
        way[to][2] = place.z;
        ++count;
        // One sample at or before the start of the window stays.
        while (count > 2 && time[at(1)] <= time[to] - 2 * consoleFrame) {
            first = at(1);
            --count;
        }
    }

    // The way along one axis at `when`. The start velocity holds before the
    // first sample.
    double wayAt(double when, unsigned axis) const {
        const float startAxis[] = {start.x, start.y, start.z};
        if (when <= time[at(0)]) return way[at(0)][axis] + (when - time[at(0)]) * startAxis[axis];
        for (unsigned i = 1; i < count; ++i) {
            const double a = time[at(i - 1)], b = time[at(i)];
            if (when > b) continue;
            const double part = b > a ? (when - a) / (b - a) : 1.0;
            return way[at(i - 1)][axis] + part * (way[at(i)][axis] - way[at(i - 1)][axis]);
        }
        return way[at(count - 1)][axis];
    }

    // The mean velocity of the last 1/30 s minus that of the 1/30 s before.
    float change(unsigned axis) const {
        const double now = time[at(count - 1)];
        const double middle = wayAt(now - consoleFrame, axis);
        return static_cast<float>((wayAt(now, axis) - 2 * middle + wayAt(now - 2 * consoleFrame, axis)) / consoleFrame);
    }
};

// The part of the old value that a filter keeps in a half step of `seconds`,
// when it keeps `part` in the half step of the console.
double keptPart(double part, double seconds) { return std::pow(part, seconds / consoleHalfStep); }

// A half step of the length of the console (30 frames per second, or a tick of
// 1/30 s) keeps the bytes of the game.
bool ownLength(double seconds) { return std::fabs(seconds - consoleHalfStep) < 1e-5; }

// CameraShake: four phases, their steps, the strength, the wanted strength and the daze.
constexpr std::uint32_t phaseOffset = 0x14, phaseStepOffset = 0x34, strengthOffset = 0x44, impactOffset = 0x48,
                        dazeOffset = 0x4C;
// The step of T1 (GlobalVars + 0x50 + 0x10), in microseconds, through the TOC slot of g_pGlobalVars.
constexpr std::uint32_t globalVarsSlot = 0xE829CC, mainStepOffset = 0x60;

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
        const Vector place = readVector(vm_read32(bodies + 4) + placeOffset);
        if (!rider.count || !same(before, rider.last) || rider.jumped(place)) rider.begin(before, place);
        else rider.add(rider.step, place);
        rider.step = dt;
        rider.last = velocity;
        // A frame of 1/30 s or longer keeps the test of the game.
        if (dt < consoleFrame - 1e-5) {
            writeFloat(self + beforeOffset, velocity.x - rider.change(0));
            writeFloat(self + beforeOffset + 4, velocity.y - rider.change(1));
            writeFloat(self + beforeOffset + 8, velocity.z - rider.change(2));
        }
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

void motorstorm_camera_shake(ppu_context* ctx) {
    const auto self = static_cast<std::uint32_t>(ctx->gpr[3]);
    const std::uint32_t globals = shakeTime() ? vm_read32(vm_read32(globalVarsSlot)) : 0;
    if (!globals) {
        game_original_camera_shake(ctx);
        return;
    }
    // The time of this call in frames of the console.
    const double frames =
        std::clamp(static_cast<double>(vm_read64(globals + mainStepOffset)) * 1e-6, 0.0, havokClamp) / consoleFrame;
    if (std::fabs(frames - 1.0) < 1e-3) {
        game_original_camera_shake(ctx);
        return;
    }
    float phase[4];
    for (std::uint32_t i = 0; i < 4; ++i) phase[i] = readFloat(self + phaseOffset + 4 * i);
    const double strength = readFloat(self + strengthOffset), impact = readFloat(self + impactOffset);
    const double daze = readFloat(self + dazeOffset);
    // The function takes 0.3 of the way to the impact and then shakes with the
    // result. It gets the strength that makes this result the wanted one.
    constexpr double part = 0.7;
    const double wanted = impact + (strength - impact) * std::pow(part, frames);
    writeFloat(self + strengthOffset, static_cast<float>((wanted - (1.0 - part) * impact) / part));
    game_original_camera_shake(ctx);
    for (std::uint32_t i = 0; i < 4; ++i) {
        // A camera without a vehicle returns before the phases move.
        if (readFloat(self + phaseOffset + 4 * i) == phase[i]) continue;
        const double step = readFloat(self + phaseStepOffset + 4 * i);
        writeFloat(self + phaseOffset + 4 * i, static_cast<float>(phase[i] + frames * step));
    }
    const double impactAfter = readFloat(self + impactOffset), dazeAfter = readFloat(self + dazeOffset);
    if (impact > 0 && impactAfter > 0)
        writeFloat(self + impactOffset, static_cast<float>(impact * std::pow(impactAfter / impact, frames)));
    if (daze > dazeAfter)
        writeFloat(self + dazeOffset, static_cast<float>(std::max(0.0, daze - frames * (daze - dazeAfter))));
}

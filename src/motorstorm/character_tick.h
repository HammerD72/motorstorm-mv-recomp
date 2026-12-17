#pragma once

// CharacterSystem::Update once per Havok tick (issue 333, candidate I: the
// rider arm pulses).
//
// Off. The game calls CharacterSystem::Update 0x005BB7A4 once per frame from
// MotorStorm::Update 0x004EBD10, after the Havok entry of the frame. The return
// address of the call is 0x004EBF04. A frame of n ticks has n world steps and
// one character update: SamplePose, ApplyRagdoll 0x00237FC4,
// DoRagdollFeedback 0x002432B0 and driveToPose 0x009A02E4 run once. One
// velocity command of applyKeyFrame 0x009A4D3C then covers all n world steps.
// The console has one tick in each frame.
//
// On (MS_CHARACTER_PER_TICK=1). The tick loop of vehicle_step_log.cpp calls
// tick() after each Havok step of the frame. tick() runs the lifted body with
// dt = the seconds of that tick. The call of the game of that frame is then a
// no-op: skip() returns true at the race site. A frame without a tick keeps the
// call of the game. The calls of VehicleViewer::HavokDependentUpdate keep their
// course. The switch needs MS_FRAME_TICKS=1 with MS_PHYSICS_HZ=30.
// Facts, cost and risks: docs/NATIVE_GAME.md.
//
// The call runs on the entry context of the thread. A copy of the context is
// not the active context of the reservation emulation: each stwcx below an
// lwarx of the call then fails forever (vendor/ps3recomp/runtime/ppu/
// ppu_loader.cpp, ppu_stwcx32). The lifted body reads r2 (TOC), r3 (this), r5
// (the flag) and f1 (dt) at its entry. tick() saves r1, r2, r3, lr and f1 of
// the entry and restores them after the call: the next tick enters
// HavokUpdate with its own values.
//
// this, TOC, the flag and the lifted body come from the last call of the game
// at the race site on the thread. Each tick compares this with the
// CharacterSystem of the game: the word at *(*(TOC + 0x18BC)). A mismatch
// makes no call and drops the capture. The call of the game of the frame then
// runs and captures again.
//
// Lines. Off: one [chartick] line per session. On: one [chartick] line at the
// first event, then one per second of host time, with the counters of the
// session.

#include "physics_clock.h"
#include "ppu_recomp.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace character_tick {

// The lifted body of CharacterSystem::Update.
using Body = void (*)(ppu_context*);
// The return address of the call of MotorStorm::Update.
constexpr std::uint32_t race_site = 0x004EBF04;
// *(TOC + 0x18BC) is the address of the pointer to the CharacterSystem.
constexpr std::uint32_t system_cell = 0x18BC;

struct State {
    // The capture: the last call of the game at the race site.
    Body body = nullptr;
    std::uint32_t self = 0, toc = 0, flag = 0;
    bool captured = false;
    unsigned updates = 0;  // character updates of the current frame
    // The counters of the session.
    std::uint64_t frames = 0, ticks = 0, calls = 0, skipped = 0, natural = 0, stale = 0, zero = 0;
    bool announced = false;
    std::chrono::steady_clock::time_point last_line{};
};

inline State& state() {
    static thread_local State value;
    return value;
}

// MS_CHARACTER_PER_TICK: an unset value or 0 is off. Another value than 1
// throws at the first read.
[[nodiscard]] inline bool on() {
    static const bool value = [] {
        const char* mode = std::getenv("MS_CHARACTER_PER_TICK");
        if (mode && std::strcmp(mode, "0") && std::strcmp(mode, "1"))
            throw std::runtime_error("MS_CHARACTER_PER_TICK must be 0 or 1");
        const bool on = mode && std::strcmp(mode, "0") != 0;
        if (on && !physics_clock::wholeTickFrames())
            throw std::runtime_error("MS_CHARACTER_PER_TICK needs MS_FRAME_TICKS=1 and MS_PHYSICS_HZ=30");
        return on;
    }();
    return value;
}

// The [chartick] line. Without `force` it prints only when the thread printed
// no line or the last line is one second old.
inline void line(bool force) {
    State& s = state();
    if (!on()) {
        // Off: one line per session, whatever `force` is.
        if (s.announced) return;
        std::fprintf(stderr, "[chartick] mode=off\n");
        s.announced = true;
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (!force && s.announced && now - s.last_line < std::chrono::seconds(1)) return;
    const std::uint64_t counts[] = {s.frames, s.ticks, s.calls, s.skipped, s.natural, s.stale, s.zero};
    std::fprintf(stderr,
                 "[chartick] mode=on frames=%llu ticks=%llu calls=%llu skipped=%llu natural=%llu stale=%llu "
                 "zero_dt=%llu self=%08X\n",
                 static_cast<unsigned long long>(counts[0]), static_cast<unsigned long long>(counts[1]),
                 static_cast<unsigned long long>(counts[2]), static_cast<unsigned long long>(counts[3]),
                 static_cast<unsigned long long>(counts[4]), static_cast<unsigned long long>(counts[5]),
                 static_cast<unsigned long long>(counts[6]), static_cast<unsigned>(s.self));
    s.announced = true;
    s.last_line = now;
}

// The entry of HavokUpdate 0x004F0BF0: the frame has no character update yet.
// A frame that ran a tick without a call of CharacterSystem::Update leaves no
// count for the next frame.
inline void frame() {
    if (!on()) return;
    State& s = state();
    s.updates = 0;
    ++s.frames;
    line(false);
}

// After a Havok step of the frame: one character update with dt = `seconds`.
inline void tick(ppu_context* context, float seconds) {
    if (!on()) return;
    State& s = state();
    ++s.ticks;
    line(false);
    if (!s.captured) return;
    // applyKeyFrame divides by the dt.
    if (!(seconds > 0.0f)) {
        ++s.zero;
        return;
    }
    if (vm_read32(vm_read32(s.toc + system_cell)) != s.self) {
        s.captured = false;
        ++s.stale;
        return;
    }
    const std::uint64_t r1 = context->gpr[1], r2 = context->gpr[2], r3 = context->gpr[3], lr = context->lr;
    const double f1 = context->fpr[1];
    context->gpr[2] = s.toc;
    context->gpr[3] = s.self;
    context->gpr[5] = s.flag;
    context->fpr[1] = seconds;
    s.body(context);
    context->gpr[1] = r1;
    context->gpr[2] = r2;
    context->gpr[3] = r3;
    context->lr = lr;
    context->fpr[1] = f1;
    ++s.calls;
    ++s.updates;
}

// At the entry of the call of the game. True: the tick loop of the frame ran
// the update, and the call is a no-op. `body` is the lifted body.
[[nodiscard]] inline bool skip(ppu_context* context, Body body) {
    State& s = state();
    if (!on()) {
        line(true);
        return false;
    }
    line(false);
    if (static_cast<std::uint32_t>(context->lr) != race_site) return false;
    s.body = body;
    s.self = static_cast<std::uint32_t>(context->gpr[3]);
    s.toc = static_cast<std::uint32_t>(context->gpr[2]);
    s.flag = static_cast<std::uint32_t>(context->gpr[5]);
    s.captured = true;
    if (!s.updates) {
        ++s.natural;
        return false;
    }
    s.updates = 0;
    ++s.skipped;
    return true;
}

}  // namespace character_tick

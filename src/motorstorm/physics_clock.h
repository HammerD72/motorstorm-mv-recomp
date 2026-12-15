#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace physics_clock {
constexpr unsigned hz = 30;
// The ticks of one frame after a stall or a load, on each path: the cap of
// the plan here and of the accumulator of the Havok wrapper without the
// plan. A longer frame drops the time above the cap.
constexpr unsigned maxTicks = 8;
constexpr std::int64_t maxFrameUs = (1000000 * maxTicks + hz / 2) / hz;

// Keep the vector bytes in guest order. The scalar uses host order.
struct ChaseInput {
    std::uint8_t velocity[16], position[16], direction[16];
    float forward;
};

inline bool enabled() {
    static const bool value = [] {
        const char* mode = std::getenv("MS_PHYSICS_HZ");
        if (!mode || !std::strcmp(mode, "0")) return false;
        if (std::strcmp(mode, "30")) throw std::runtime_error("MS_PHYSICS_HZ must be 0 or 30");
        return true;
    }();
    return value;
}

// One clock for all (issue 333, the limb quiver). With MS_FRAME_TICKS=1 the
// frame wrapper of frame_time.cpp plans the whole ticks of a frame here, T1
// gets the time of these ticks, and the Havok wrapper of
// vehicle_step_log.cpp runs the same count. Animation, IK, camera and Havok
// then step with one time, as on the console. 0 keeps the step of before: T1
// holds the measured time and the Havok wrapper owns an accumulator. An unset
// value is 1 with the clock of MS_PHYSICS_HZ, and has no effect without it.
inline bool wholeTickFrames() {
    static const bool value = [] {
        const char* mode = std::getenv("MS_FRAME_TICKS");
        if (mode && std::strcmp(mode, "0") && std::strcmp(mode, "1"))
            throw std::runtime_error("MS_FRAME_TICKS must be 0 or 1");
        return mode ? std::strcmp(mode, "0") != 0 : enabled();
    }();
    return value && enabled();
}

// The step of T1 for one tick: the fixed step of the game at 30 Hz
// (TimeMode::updateValues 0x672CC8: 1,000,000 / 30 microseconds, truncated).
constexpr std::int64_t tickUs = (1000000 + hz / 2) / hz;

// The plan of one frame: what the frame words give the game and what Havok runs.
struct FramePlan {
    unsigned ticks = 0;        // whole ticks of the frame
    std::int64_t frameUs = 0;  // ticks x tickUs: the time that T1 gets
    std::int64_t droppedUs = 0; // wall time above the cap
    float firstSeconds = 0;    // world time of the first tick
    float tickSeconds = 0;     // world time of each later tick
};

// The world clock of a thread. Units are 1/30 microsecond, so one tick is
// 1,000,000 units. `phase` is the unfinished tick; `scaled` is its part in
// world time, for a change of the time rate inside a tick (the death cam).
// `micro` is the fraction of a microsecond that T1 did not get: a tick is
// 33,333.33 us and T1 takes whole microseconds.
struct Clock {
    double phase = 0;
    double scaled = 0;
    double micro = 0;
    FramePlan plan;
    unsigned plannedTicks = 0;  // ticks of the last plan; takePlan() keeps this count
};

// One clock for each thread. The function is inline: both wrappers of one
// executable share the clock.
inline Clock& clock() {
    static thread_local Clock value;
    return value;
}

// A pause, a scene change or a time rate that is not positive drops the
// unfinished tick and the plan.
inline void resetFrame() { clock() = Clock{}; }

// The number of plans of the thread. The hook entries of one frame share it.
// A pause does not change it.
inline unsigned& planCount() {
    static thread_local unsigned value = 0;
    return value;
}

// Plans a frame of `wallUs` microseconds at the time rate `rate`. The frame
// wrapper calls this once per frame, before it writes the frame words. The
// plan replaces a plan that HavokUpdate did not take: a frame without a world
// update does not count its time.
inline FramePlan planFrame(std::int64_t wallUs, double rate) {
    constexpr double tick = 1000000.0;
    constexpr double limit = maxTicks * tick;
    Clock& c = clock();
    ++planCount();
    FramePlan plan;
    // Limit this frame, not the partial tick saved before the stall.
    double remaining = static_cast<double>(std::max<std::int64_t>(0, wallUs)) * hz;
    if (remaining > limit) {
        const double droppedUs = (remaining - limit) / hz;
        if (droppedUs >= 1.0)
            std::fprintf(stderr, "[physics] dropped_us=%.0f\n", droppedUs);
        plan.droppedUs = static_cast<std::int64_t>(droppedUs);
        remaining = limit;
    }
    // Carry the rounding debt instead of alternating zero and two ticks at a
    // 33,333 / 33,334 us boundary: the unfinished tick of the last frame ends
    // the first tick of this frame.
    // A frame of 33,333 us is one tick of 33,333.33 us: one microsecond of
    // slack (30 units) ends the tick. Without it, frames of exactly 33,333 us
    // give zero ticks.
    double needed = tick - c.phase;
    const double firstNeeded = needed;
    while (needed <= remaining + hz && plan.ticks < maxTicks) {
        remaining -= needed;
        needed = tick;
        ++plan.ticks;
    }
    if (plan.ticks) {
        plan.firstSeconds = static_cast<float>((c.scaled + firstNeeded * rate) / (hz * tick));
        plan.tickSeconds = static_cast<float>(rate / hz);
        c.phase = c.scaled = 0;
    }
    c.phase += remaining;
    c.scaled += remaining * rate;
    plan.frameUs = static_cast<std::int64_t>(plan.ticks) * tickUs;
    // Give the microseconds back on the third ticks: without them the sum of
    // T1 falls 10 us per second behind the wall time.
    c.micro += plan.ticks * (tick / hz - tickUs);
    while (c.micro >= 1.0) {
        ++plan.frameUs;
        c.micro -= 1.0;
    }
    c.plan = plan;
    c.plannedTicks = plan.ticks;
    return plan;
}

// The Havok wrapper takes the plan of the frame. A second HavokUpdate in the
// same frame, or one without a plan, runs no tick.
inline FramePlan takePlan() {
    const FramePlan plan = clock().plan;
    clock().plan = FramePlan{};
    return plan;
}
} // namespace physics_clock

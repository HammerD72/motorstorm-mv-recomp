// The pace of the console: 30 frames per second of the real-time timer of the game.
#pragma once
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

extern "C" uint8_t* vm_base;

namespace console_pace {
constexpr std::uint32_t kGlobalVars = 0x10138E40; // g_pGlobalVars
constexpr std::uint32_t kRealTime = 0x98;         // T3 (+0x90): its time in microseconds
constexpr std::uint32_t kRealStep = 0xA0;         // T3: its last step
constexpr std::uint32_t kRaceStep = 0x60;         // T1 (+0x50), the time of the race: its last step
constexpr std::uint32_t kRaceMode = 0x68;         // T1: its time mode, with the time rate at +0x14
constexpr std::uint32_t kPaused = 0x6C;           // T1 stands still
constexpr std::int64_t kTick = 33333;             // a frame of the console
constexpr std::int64_t kSlack = 2000;             // the frames of a game at 30 per second are not all equal

inline bool setting(const char* name, bool initial) {
    const char* text = std::getenv(name);
    if (text && std::strcmp(text, "0") && std::strcmp(text, "1")) throw std::runtime_error(std::string(name) + " must be 0 or 1");
    return text ? *text == '1' : initial;
}
// MS_CONSOLE_FRAMES=0, or MS_FRAME_TIME=0: each call of the game counts.
inline bool enabled() {
    static const bool value = setting("MS_CONSOLE_FRAMES", true) && setting("MS_FRAME_TIME", true);
    return value;
}

inline std::uint32_t load(std::uint32_t at) { std::uint32_t v; std::memcpy(&v, vm_base + at, 4); return __builtin_bswap32(v); }
inline void store(std::uint32_t at, std::uint32_t v) { v = __builtin_bswap32(v); std::memcpy(vm_base + at, &v, 4); }
inline std::uint64_t load64(std::uint32_t at) { std::uint64_t v; std::memcpy(&v, vm_base + at, 8); return __builtin_bswap64(v); }
inline void store64(std::uint32_t at, std::uint64_t v) { v = __builtin_bswap64(v); std::memcpy(vm_base + at, &v, 8); }
inline float load_float(std::uint32_t at) { const std::uint32_t v = load(at); float f; std::memcpy(&f, &v, 4); return f; }
inline void store_float(std::uint32_t at, float f) { std::uint32_t v; std::memcpy(&v, &f, 4); store(at, v); }

// The time of T3, stepped once per frame in ClientHandler::updateInput (0x456E3C).
// False before the game has its variables.
inline bool real_time(std::int64_t& now) {
    const std::uint32_t globals = load(kGlobalVars);
    if (!globals) return false;
    now = static_cast<std::int64_t>(load64(globals + kRealTime));
    return true;
}

// The race stands still.
inline bool paused() {
    const std::uint32_t globals = load(kGlobalVars);
    return globals && vm_base[globals + kPaused];
}

// `us` microseconds in frames of the console. A longer frame counts as one.
inline double frames_of(double us) { return us >= kTick - kSlack ? 1.0 : us > 0 ? us / kTick : 0.0; }

// The length of this frame in frames of the console: the step of T3. 1 with the switch off.
inline double frames() {
    const std::uint32_t globals = enabled() ? load(kGlobalVars) : 0;
    return globals ? frames_of(static_cast<double>(static_cast<std::int64_t>(load64(globals + kRealStep)))) : 1.0;
}

// The same by the step of T1, without its time rate (the slow motion of a crash). 1 when T1 has no step.
inline double race_frames() {
    const std::uint32_t globals = enabled() ? load(kGlobalVars) : 0, mode = globals ? load(globals + kRaceMode) : 0;
    const double rate = mode ? load_float(mode + 0x14) : 1.0, step = globals ? static_cast<double>(static_cast<std::int64_t>(load64(globals + kRaceStep))) : 0;
    return step > 0 ? frames_of(rate > 0.01 && rate < 1.0 ? step / rate : step) : 1.0;
}

struct Pace {
    std::int64_t time = 0; // of the last call
    std::int64_t owed = 0; // the time that has no step yet

    // True when a call at `now` is a frame of the console. `restart` begins with one.
    bool step(bool restart, std::int64_t now) {
        const std::int64_t passed = now - time;
        time = now;
        if (restart || passed < 0) {
            owed = 0;
            return true;
        }
        owed += passed;
        if (owed < kTick - kSlack) return false;
        owed -= kTick;
        owed %= kTick; // a frame of the console that took longer was one frame too; those who take turns still do
        return true;
    }
};
}

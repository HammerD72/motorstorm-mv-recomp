// The pace of the console: 30 frames per second of the real-time timer of the game.
#pragma once
#include <cstdint>
#include <cstring>

extern "C" uint8_t* vm_base;

namespace console_pace {
constexpr std::uint32_t kGlobalVars = 0x10138E40; // g_pGlobalVars
constexpr std::uint32_t kRealTime = 0x98;         // T3 (+0x90): its time in microseconds
constexpr std::int64_t kTick = 33333;             // a frame of the console
constexpr std::int64_t kSlack = 2000;             // the frames of a game at 30 per second are not all equal

// The time of T3, stepped once per frame in ClientHandler::updateInput (0x456E3C).
// False before the game has its variables.
inline bool real_time(std::int64_t& now) {
    std::uint32_t globals;
    std::memcpy(&globals, vm_base + kGlobalVars, 4);
    globals = __builtin_bswap32(globals);
    if (!globals) return false;
    std::uint64_t time;
    std::memcpy(&time, vm_base + globals + kRealTime, 8);
    now = static_cast<std::int64_t>(__builtin_bswap64(time));
    return true;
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

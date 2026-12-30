// The pace of the console: 30 frames per second of the real-time timer of the game.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

extern "C" uint8_t* vm_base;

namespace console_pace {
constexpr std::uint32_t kGlobalVars = 0x10138E40; // g_pGlobalVars
constexpr std::uint32_t kRealTime = 0x98;         // T3 (+0x90): its time in microseconds
constexpr std::uint32_t kRealStep = 0xA0;         // T3: its last step
constexpr std::uint32_t kRaceMode = 0x68;         // T1 (+0x50), the time of the race: its time mode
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

// A number of the game that one call finds changed. It goes back at the end of the
// block, also when the call throws.
class Borrowed {
public:
    explicit Borrowed(std::uint32_t at) : at(at), kept(load(at)) {}
    ~Borrowed() { store(at, kept); }
    Borrowed(const Borrowed&) = delete;
    Borrowed& operator=(const Borrowed&) = delete;

private:
    std::uint32_t at, kept;
};

// MS_CONSOLE_FRAMES_LOG=1 writes a line every 10 seconds of T3: for each name the calls
// that a rule picked, and all calls.
template <unsigned count>
class Log {
public:
    Log(const char* head, const char* const (&names)[count]) : head(head), names(names) {}

    void add(unsigned which, bool pick) {
        static const bool on = setting("MS_CONSOLE_FRAMES_LOG", false);
        std::int64_t now;
        if (!on || !real_time(now)) return;
        if (!running || now < start) begin(now); // the timer starts again
        all[which]++;
        picked[which] += pick;
        if (now - start < 10'000'000) return;
        char line[800];
        int size = std::snprintf(line, sizeof line, "[%s]", head);
        for (unsigned i = 0; i < count; i++)
            if (all[i]) size += std::snprintf(line + size, sizeof line - size, " %s %u/%u", names[i], picked[i], all[i]);
        std::fprintf(stderr, "%s\n", line);
        begin(now);
    }

private:
    void begin(std::int64_t now) {
        running = true;
        start = now;
        std::memset(all, 0, sizeof all);
        std::memset(picked, 0, sizeof picked);
    }
    const char* head;
    const char* const (&names)[count];
    unsigned picked[count] = {}, all[count] = {};
    std::int64_t start = 0;
    bool running = false;
};
}

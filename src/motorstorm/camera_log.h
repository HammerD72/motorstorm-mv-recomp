#pragma once
// MS_CAMERA_LOG=1 writes the place of the race camera and of its vehicle to native.err, one line for each update:
//
//   [camera] n=412 view=vehicle id=00F0C102 us=8123456 t1=8021 p=x,y,z v=x,y,z c=x,y,z f=x,y,z
//
// n: number of the update since the start, once per picture of a race. us: clock of the host since the first line.
// t1: step of the race (T1) for this picture. Both are microseconds. p and v: place and speed of the vehicle.
// c and f: place and direction of the camera that draws the picture. An update without a vehicle or a camera
// has no line, but it counts. scripts/analysis/camera_report.py measures the jumps of the view from the lines.
// The log reads guest memory and writes none. Guest addresses are those of the debug ELF.
#include "race_clock.h"
#include <chrono>
#include <cstdint>
#include <cstdio>

namespace camera_log {
constexpr std::uint32_t kCamera = 0x10138E10;     // g_pCamera: +0x10 its matrix, row 2 the direction, row 3 the place
constexpr std::uint32_t kDirection = 0x30, kEye = 0x40;
constexpr std::uint32_t kVehicles = 0x10138E80;   // g_pGameVehicleSystem: a slot for each vehicle (GetVehicleState 0x64DFDC)
constexpr std::uint32_t kFirstId = 0x00F0C0FF, kSlots = 16, kSlotBytes = 0x58;
constexpr std::uint32_t kBody = 0x0C, kActive = 0x10, kId = 0x18;   // of a slot
constexpr std::uint32_t kSpeed = 0x10, kPlace = 0x20;               // of the body

inline bool enabled() {
    static const bool value = race_clock::setting("MS_CAMERA_LOG");
    return value;
}

// The body of an active vehicle, or 0.
inline std::uint32_t vehicle_body(std::uint32_t id) {
    const std::uint32_t slot = id - kFirstId, system = vm_read32(kVehicles);
    if (slot >= kSlots || !system) return 0;
    const std::uint32_t entry = system + slot * kSlotBytes;
    return vm_read8(entry + kActive) && vm_read32(entry + kId) == id ? vm_read32(entry + kBody) : 0;
}

inline thread_local unsigned depth = 0;   // updates inside of each other
inline std::uint64_t count = 0;           // of all views: one thread moves the race camera
inline std::int64_t clock_us() {          // since the first call
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
}

// Three numbers of the game, as a line shows them.
struct Text {
    char characters[80];
    Text(std::uint32_t address, int digits) {
        std::snprintf(characters, sizeof characters, "%.*f,%.*f,%.*f", digits, race_clock::read_float(address), digits,
                      race_clock::read_float(address + 4), digits, race_clock::read_float(address + 8));
    }
};

// Runs an update of the camera of a vehicle and writes its line. The game starts one camera inside of the update of
// another one: that is one picture and one line. An update that throws has no line.
template <class Update> void around(const char* view, std::uint32_t id, Update update) {
    if (!enabled()) return update();
    struct Level {
        Level() { ++depth; }
        ~Level() { --depth; }
    } level;
    update();
    if (depth != 1) return;
    ++count;
    const std::uint32_t camera = vm_read32(kCamera), body = vehicle_body(id), step = race_clock::step_address();
    if (!camera || !body || !step) return;
    std::fprintf(stderr, "[camera] n=%llu view=%s id=%08X us=%lld t1=%llu p=%s v=%s c=%s f=%s\n", static_cast<unsigned long long>(count),
                 view, static_cast<unsigned>(id), static_cast<long long>(clock_us()), static_cast<unsigned long long>(vm_read64(step)),
                 Text(body + kPlace, 4).characters, Text(body + kSpeed, 3).characters, Text(camera + kEye, 4).characters,
                 Text(camera + kDirection, 5).characters);
}
}  // namespace camera_log

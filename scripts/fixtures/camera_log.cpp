// Fixture of scripts/check_camera_log.py: both camera hooks with an authored race, for src/motorstorm/camera_log.h.
// The log of the run goes to stderr. No game data.
#include "ppu_recomp.h"
#include <stdexcept>

void motorstorm_vehicle_camera(ppu_context*);
void motorstorm_fixed_camera(ppu_context*);

constexpr std::uint32_t kCamera = 0x40010000, kVehicles = 0x40020000, kBody = 0x40030000, kSlot = kVehicles + 3 * 0x58;
constexpr std::uint32_t kId = 0x00F0C0FF + 3;
struct GuestJump {};
static bool jump = false, nested = false;
static double moved = 0;   // each update of the game moves its camera

static void update(ppu_context* context) {
    if (jump) throw GuestJump{};
    moved += 0.25;
    race::put(kCamera + 0x40, -10.5 + moved);
    for (int i = 3; i < 12; ++i) context->gpr[i] = 0xDEAD0000u + static_cast<unsigned>(i);   // a call keeps none of them
}
void game_original_vehicle_camera(ppu_context* context) {
    if (nested) {
        ppu_context inside{};
        inside.gpr[5] = kId;
        motorstorm_fixed_camera(&inside);
    }
    update(context);
}
void game_original_fixed_camera(ppu_context* context) { update(context); }

static void call(void (*camera)(ppu_context*), std::uint64_t first, std::uint64_t second) {
    ppu_context context{};
    context.gpr[4] = first;
    context.gpr[5] = second;
    try {
        camera(&context);
    } catch (const GuestJump&) {
    }
}
static void vehicle(std::uint32_t id = kId) { call(motorstorm_vehicle_camera, id, 0x40040000); }
// The word at an address gets another value for one update.
static void without(std::uint32_t address, std::uint32_t value = 0) {
    const std::uint32_t kept = race::word(address);
    race::word(address) = value;
    vehicle();
    race::word(address) = kept;
}

int main() {
    race::begin();
    race::word(0x10138E10) = kCamera;
    race::word(0x10138E80) = kVehicles;
    // The slot, and two that nobody may read: one behind the last slot, and one below an empty pointer.
    for (const std::uint32_t slot : {kSlot, kVehicles + 16 * 0x58, std::uint32_t(3 * 0x58)}) {
        race::word(slot + 0x0C) = kBody;
        race::word(slot + 0x10) = 0x01000000;
        race::word(slot + 0x18) = slot == kVehicles + 16 * 0x58 ? 0x00F0C0FF + 16 : kId;
    }
    for (std::uint32_t i = 0; i < 3; ++i) {
        race::put(kBody + 0x10 + 4 * i, 20.0 + i);
        race::put(kBody + 0x20 + 4 * i, 1234.5 - 1000.0 * i);
        race::put(kCamera + 0x30 + 4 * i, i == 2 ? -1.0 : 0.125 * i);
        race::put(kCamera + 0x40 + 4 * i, 7.0625 * i);
    }
    race::step(33333);
    const unsigned stores = race::stores;
    vehicle();                                                   // 1
    race::step(0x100000005);
    call(motorstorm_fixed_camera, 0x1000000Au, kId);             // 2: the entity comes first
    nested = true;
    vehicle();                                                   // 3: two updates of the game, one picture
    nested = false;
    jump = true;
    vehicle();                                                   // no picture
    jump = false;
    vehicle();                                                   // 4
    without(0x10138E10);                                         // 5 to 10: no camera, no vehicles, no body, a free slot,
    without(0x10138E80);                                         // another vehicle in the slot, no global variables
    without(kSlot + 0x0C);
    without(kSlot + 0x10, 0x00FFFFFF);
    without(kSlot + 0x18, kId + 1);
    without(0x10138E40);
    vehicle(0x00F0C0FF + 16);                                    // 11, 12: no slot
    vehicle(0x00F0C0FE);
    vehicle();                                                   // 13
    CHECK(race::stores == stores);
    if (race::bad) return 1;
    std::puts("camera log: passed");
    return 0;
}

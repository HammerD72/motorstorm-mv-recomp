// MS_AI_DRIVE=1: the game's own AI drives the player's vehicle in each offline race,
// for unattended test runs with a moving vehicle in the pack. Off by default.
//
// The game has the switch for this: AIRaceGod::SetAIControlOverPlayerVehicle(bool)
// (0x14C68C) marks the player's driver as an AI driver and turns the pad off for the
// vehicle. The game calls it with true at the finish line, and SetupRace calls it with
// false. EnableClientControl, a reset to the track and the end of a death cam turn the
// pad on again, so the hook looks at both marks after each AIRaceGod::Update (0x14ECB4)
// and calls the game function when one of them is not set.
//
// Each reset of the player's vehicle also starts a wait: AIDriverState::Update (0x15C074) takes the
// inputs away and holds the handbrake until the pad steers, accelerates or brakes. Drivers of the AI
// never wait, so the hook ends the wait before it gives the vehicle to the AI.
//
// A vehicle that rolled over stands where it landed. The AI does not get it away from there, because
// a player presses SELECT for that. After four seconds of race time on one spot the hook does what the
// press does: AIRaceGod::ResetPlayerToTrack (0x14C9B4), as in DRIVER::Update (0x8668C).
// Guest addresses are those of the debug ELF.
#include "ppu_recomp.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

void game_original_ai_race_god_update(ppu_context*);
void func_0014C68C(ppu_context*);  // AIRaceGod::SetAIControlOverPlayerVehicle(bool)
void func_0014C9B4(ppu_context*);  // AIRaceGod::ResetPlayerToTrack()
extern "C" uint8_t* vm_base;

namespace {
constexpr std::uint32_t kRaceManager = 0x10138DA8;    // g_pAIRaceManager
constexpr std::uint32_t kClientHandler = 0x10138E00;  // g_pClientHandler
constexpr std::uint32_t kGlobalSettings = 0x10138E48; // g_pGlobalSettings
constexpr std::uint32_t kPlayerDriver = 0x114;        // AIRaceGod: index of the player's driver, -1 = none
constexpr std::uint32_t kDrivers = 20, kDriverBytes = 0x450;
constexpr std::uint32_t kDriverIsAi = 0x1D8;          // word in the race manager, per driver
constexpr std::uint32_t kDriverState = 0x10 + 0x25C;  // word there, per driver: its AIDriverState
constexpr std::uint32_t kDead = 0x5;                  // byte in the state: the death cam runs, and the game puts the vehicle back after it
constexpr std::uint32_t kPadWait = 0x30;              // float in the state: above 0, the vehicle waits for the pad
constexpr std::uint32_t kPadDrives = 0x11;            // byte in the client handler, client 0
constexpr std::uint32_t kOnline = 0xDC;               // word in the global settings, 1 = online race
constexpr std::uint32_t kGlobalVars = 0x10138E40;     // g_pGlobalVars
constexpr std::uint32_t kRaceStep = 0x60;             // its race time of this frame, in microseconds
constexpr std::uint32_t kPlace = 0x10 + 0xE0;         // three floats in the race manager, per driver
constexpr std::uint64_t kPatience = 4000000;

bool enabled() {
    static const bool value = [] {
        const char* mode = std::getenv("MS_AI_DRIVE");
        return mode && !std::strcmp(mode, "1");
    }();
    return value;
}

std::uint32_t word(std::uint32_t address) {
    const std::uint8_t* p = vm_base + address;
    return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3];
}

void leave_spot(ppu_context* context, std::uint32_t god, std::uint32_t place) {
    static float spot[3];
    static std::uint64_t waited;
    const std::uint32_t globals = word(kGlobalVars);
    if (!globals) return;
    float now[3], way = 0;
    for (int i = 0; i < 3; ++i) {
        const std::uint32_t bits = word(place + 4 * i);
        std::memcpy(&now[i], &bits, 4);
        way += (now[i] - spot[i]) * (now[i] - spot[i]);
    }
    if (!(way < 1.0f)) {   // a metre away from the spot
        std::memcpy(spot, now, sizeof spot);
        waited = 0;
        return;
    }
    waited += std::uint64_t(word(globals + kRaceStep)) << 32 | word(globals + kRaceStep + 4);
    if (waited < kPatience) return;
    waited = 0;
    context->gpr[3] = god;
    func_0014C9B4(context);
    std::fprintf(stderr, "[ai-drive] the vehicle stood still: back on the track\n");
}
}

void motorstorm_ai_race_god_update(ppu_context* context) {
    const std::uint32_t god = static_cast<std::uint32_t>(context->gpr[3]);
    // Both callers run during the intro. Each keeps the MotorStorm object
    // in a different register. Save the caller before Update changes LR.
    const auto caller = context->lr;
    game_original_ai_race_god_update(context);
    if (!enabled() || !god) return;
    std::uint32_t construct;
    if (caller == 0x004EBF80) construct = static_cast<std::uint32_t>(context->gpr[30]);
    else if (caller == 0x004EAF00) construct = static_cast<std::uint32_t>(context->gpr[29]);
    else return;
    // GAMEFLOWMANAGER::onMsgUpdate sets state 14 at 0x391FB8, just before StartRace.
    const auto flow = construct ? word(construct + 0x48) : 0u;
    if (!flow || word(flow + 0x68) != 14) return;
    const std::uint32_t manager = word(kRaceManager), client = word(kClientHandler), settings = word(kGlobalSettings);
    const std::uint32_t driver = word(god + kPlayerDriver);
    // The game function stops the program without the two objects.
    if (!manager || !client || driver >= kDrivers || !settings || word(settings + kOnline) != 0) return;
    const std::uint32_t slot = manager + driver * kDriverBytes, state = word(slot + kDriverState);
    if (!state) return;
    if (word(slot + kDriverIsAi) == 1 && !vm_base[client + kPadDrives]) {
        if (!vm_base[state + kDead]) leave_spot(context, god, slot + kPlace);
        return;
    }
    std::memset(vm_base + state + kPadWait, 0, 4);
    context->gpr[3] = god;
    context->gpr[4] = 1;
    func_0014C68C(context);
    std::fprintf(stderr, "[ai-drive] the AI drives the player's vehicle (driver %u)\n", driver);
}

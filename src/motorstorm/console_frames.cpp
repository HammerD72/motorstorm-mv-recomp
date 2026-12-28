// Parts of the game that count its frames keep the pace of the console.
//
// The console drew 30 frames per second, and some parts of the game count the calls
// of their update as time. At a higher frame rate they ran too fast. A hook gives
// each object 30 counted calls per second, on the clock of the real-time timer of the
// game (T3 of GlobalVars), which also runs while the race is paused.
//
// A call between two of them either does not run at all:
//  - VehicleComponent::AmbientSplat (0x320780): one new spot of mud on a vehicle per
//    call.
//  - VehicleMud::Render (0x6E3474): draws the new mud and dents of a vehicle on the
//    six sides of its mud map. What waits is drawn by the next counted call. Each
//    32nd call also takes some mud off again.
//  - GagActionDamage::Update (0x198A90): one hit on the vehicle per call.
//  - GameVehicleSystem::LogicUpdate (0x651E04): only counts down the constraints
//    between two vehicles, and ends those that are over.
// or it runs and its counter goes back:
//  - VehicleComponent::onMsgUpdate (0x3373CC): the strong start of a boost lasts 30
//    calls, and the blur of a boost comes and goes by a fixed amount per call.
//  - VehicleComponent::onMsgGetGhostedFlash (0x321438): a vehicle that came back to
//    the track is not drawn in every second call.
//  - OsdSystemComponent::UpdateTemperatureGauge (0x4BFA60): place and brightness of
//    the boost gauge when it shakes.
//  - OsdSystemComponent::DisplayBloomFlash (0x4BFCB8): a flash of 16 calls.
//  - GagActionOnStartLine::revEngine (0x1AF474): the AI plays recorded patterns of the
//    accelerator, one value per call; ::Update (0x1AF7CC): the calls until it starts.
//  - GagActionLockWheels::Update (0x1A83F0), GagActionIndecision::UpdateTime
//    (0x1A6B50): the length of the action in calls.
//  - GagActionStayInverted::Update (0x1D13C8): a vehicle that lies on its roof for more
//    than 120 calls.
//
// A frame of 1/30 s or more counts each time, so a game at 30 frames per second does
// what it did. MS_CONSOLE_FRAMES=0, or MS_FRAME_TIME=0, counts each call.
// MS_CONSOLE_FRAMES_LOG=1 writes the calls and the counted calls every 10 seconds.
// Guest addresses are those of the debug ELF. The game calls all of them on its main
// thread.
#include "ppu_recomp.h"
#include "console_pace.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

void game_original_ambient_splat(ppu_context*);
void game_original_vehicle_mud_render(ppu_context*);
void game_original_vehicle_update(ppu_context*);
void game_original_gag_damage_update(ppu_context*);
void game_original_vehicle_logic_update(ppu_context*);
void game_original_ghosted_flash(ppu_context*);
void game_original_temperature_gauge(ppu_context*);
void game_original_bloom_flash(ppu_context*);
void game_original_gag_rev_engine(ppu_context*);
void game_original_gag_start_line_update(ppu_context*);
void game_original_gag_lock_wheels_update(ppu_context*);
void game_original_gag_indecision_time(ppu_context*);
void game_original_gag_stay_inverted_update(ppu_context*);
extern "C" uint8_t* vm_base;

namespace {
enum Part : unsigned { splat, mud, vehicle, damage, constraints, ghost, gauge, bloom, rev, start_line, lock_wheels, indecision, inverted, part_count };
const char* const kNames[part_count] = {"splat", "mud", "vehicle", "damage", "constraints", "ghost", "gauge", "bloom", "rev", "start", "lock", "indecision", "inverted"};
constexpr std::uint32_t kGaugeOffset = 0x1013AA80, kGaugeAlpha = 0x10065B24;
constexpr std::uint32_t kGlobalSettings = 0x10138E48;               // g_pGlobalSettings
constexpr std::uint32_t kBlurRise = 0xB4, kBlurFall = 0xB8;         // of GlobalSettings, per call
constexpr std::uint32_t kStrongBoost = 0x440;                       // of VehicleComponent: calls until its end
constexpr std::uint32_t kRenderSystem = 0x68, kMudNumber = 0x64C;   // of VehicleMud
constexpr std::uint32_t kPresented = 0x2B0;                         // of RenderSystem: frames

bool setting(const char* name, bool initial) {
    const char* text = std::getenv(name);
    if (text && std::strcmp(text, "0") && std::strcmp(text, "1")) throw std::runtime_error(std::string(name) + " must be 0 or 1");
    return text ? *text == '1' : initial;
}
bool enabled() {
    static const bool value = setting("MS_CONSOLE_FRAMES", true) && setting("MS_FRAME_TIME", true);
    return value;
}

std::uint32_t load(std::uint32_t at) { std::uint32_t v; std::memcpy(&v, vm_base + at, 4); return __builtin_bswap32(v); }
void store(std::uint32_t at, std::uint32_t v) { v = __builtin_bswap32(v); std::memcpy(vm_base + at, &v, 4); }

void report(Part part, bool counted, std::int64_t now) {
    static const bool on = setting("MS_CONSOLE_FRAMES_LOG", false);
    static unsigned calls[part_count], frames[part_count];
    static std::int64_t last;
    if (!on) return;
    calls[part]++;
    frames[part] += counted;
    if (now - last < 10'000'000 && now >= last) return;
    char line[400];
    int size = std::snprintf(line, sizeof line, "[pace]");
    for (unsigned i = 0; i < part_count; i++)
        if (calls[i]) size += std::snprintf(line + size, sizeof line - size, " %s %u/%u", kNames[i], frames[i], calls[i]);
    std::fprintf(stderr, "%s\n", line);
    std::memset(calls, 0, sizeof calls);
    std::memset(frames, 0, sizeof frames);
    last = now;
}

// True when the call is one that the console counted. Each object has its own pace.
// `calls` gets the number of the counted calls of the object, and 0 when each call counts.
bool counted(Part part, const ppu_context* context, std::uint32_t* calls = nullptr) {
    std::int64_t now;
    if (calls) *calls = 0;
    if (!enabled() || !console_pace::real_time(now)) return true;
    static struct Entry { std::uint32_t object; Part part; std::uint32_t calls; console_pace::Pace pace; } entries[256];
    const std::uint32_t object = static_cast<std::uint32_t>(context->gpr[3]), mixed = (object >> 4) * 0x9E3779B1u + part * 0x61C88647u;
    Entry* entry = &entries[mixed >> 24];
    bool known = false;
    for (std::uint32_t i = 0; i < 32 && !known; i++) { // no place: the entry that was not used for the longest time
        Entry& e = entries[((mixed >> 24) + i) & 255u];
        known = e.object == object && e.part == part;
        if (known || e.pace.time < entry->pace.time) entry = &e;
    }
    const bool result = entry->pace.step(!known, now);
    if (!known) {
        entry->object = object;
        entry->part = part;
        // The vehicles take turns: their mud is not drawn in the same frame.
        if (part == mud) entry->pace.owed = static_cast<std::int64_t>(mixed) % console_pace::kTick;
    }
    entry->calls += result;
    if (calls) *calls = entry->calls;
    report(part, result, now);
    return result;
}

// Runs the function. Not counted, a counter that made one step goes back: true then.
bool held(Part part, ppu_context* context, void (*original)(ppu_context*), std::uint32_t offset, std::int32_t step) {
    const std::uint32_t at = static_cast<std::uint32_t>(context->gpr[3]) + offset, before = load(at);
    const bool frame = counted(part, context);
    original(context);
    if (frame || load(at) != before + static_cast<std::uint32_t>(step)) return false;
    store(at, before);
    return true;
}
}

void motorstorm_ambient_splat(ppu_context* context) {
    if (counted(splat, context)) game_original_ambient_splat(context);
}
void motorstorm_vehicle_mud_render(ppu_context* context) {
    const std::uint32_t object = static_cast<std::uint32_t>(context->gpr[3]);
    std::uint32_t calls;
    if (!counted(mud, context, &calls)) return;
    // The game takes mud off when (presented frames + number of the vehicle) & 31 is 0. At a
    // steady 60 or 120 frames per second that frame is always or never a counted one, so the
    // counted calls take the place of the presented frames.
    const std::uint32_t number = load(object + kMudNumber);
    if (calls) store(object + kMudNumber, number + calls - load(load(object + kRenderSystem) + kPresented));
    game_original_vehicle_mud_render(context);
    store(object + kMudNumber, number);
}
void motorstorm_vehicle_update(ppu_context* context) {
    if (counted(vehicle, context)) return game_original_vehicle_update(context);
    // The call takes 1 off the counter of the strong start, and at 0 the normal boost begins.
    // So the counter goes up before the call, and back when the call left it alone.
    const std::uint32_t at = static_cast<std::uint32_t>(context->gpr[3]) + kStrongBoost, left = load(at), settings = load(kGlobalSettings);
    const bool strong = static_cast<std::int32_t>(left) > 0;
    std::uint32_t rise = 0, fall = 0;
    if (strong) store(at, left + 1);
    if (settings) {
        rise = load(settings + kBlurRise);
        fall = load(settings + kBlurFall);
        store(settings + kBlurRise, 0);
        store(settings + kBlurFall, 0);
    }
    game_original_vehicle_update(context);
    if (settings) {
        store(settings + kBlurRise, rise);
        store(settings + kBlurFall, fall);
    }
    if (strong && load(at) == left + 1) store(at, left);
}
void motorstorm_gag_damage_update(ppu_context* context) {
    if (counted(damage, context)) game_original_gag_damage_update(context);
    else context->gpr[3] = 0; // it goes on
}
void motorstorm_vehicle_logic_update(ppu_context* context) {
    if (counted(constraints, context)) game_original_vehicle_logic_update(context);
}

void motorstorm_ghosted_flash(ppu_context* context) { held(ghost, context, game_original_ghosted_flash, 0x110, 1); }
void motorstorm_temperature_gauge(ppu_context* context) {
    const std::uint32_t x = load(kGaugeOffset), y = load(kGaugeOffset + 4), alpha = load(kGaugeAlpha);
    if (!held(gauge, context, game_original_temperature_gauge, 0x704, 1)) return;
    store(kGaugeOffset, x);
    store(kGaugeOffset + 4, y);
    store(kGaugeAlpha, alpha);
}
void motorstorm_bloom_flash(ppu_context* context) { held(bloom, context, game_original_bloom_flash, 0x698, 1); }
void motorstorm_gag_rev_engine(ppu_context* context) { held(rev, context, game_original_gag_rev_engine, 0x88, 1); }
// The answer is 0 while the action goes on, but 1 for UpdateTime.
void motorstorm_gag_start_line_update(ppu_context* context) {
    if (held(start_line, context, game_original_gag_start_line_update, 0x74, -1)) context->gpr[3] = 0;
}
void motorstorm_gag_lock_wheels_update(ppu_context* context) {
    if (held(lock_wheels, context, game_original_gag_lock_wheels_update, 0x74, -1)) context->gpr[3] = 0;
}
void motorstorm_gag_indecision_time(ppu_context* context) {
    if (held(indecision, context, game_original_gag_indecision_time, 0x6C, -1)) context->gpr[3] = 1;
}
void motorstorm_gag_stay_inverted_update(ppu_context* context) { held(inverted, context, game_original_gag_stay_inverted_update, 0x7C, 1); }

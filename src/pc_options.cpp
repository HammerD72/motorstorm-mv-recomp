#include "pc_options.h"

#include "motorstorm/hud_place.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

extern "C" void cellGcm_set_flip_limit_fps(unsigned fps);   // GCM_FLIP_LIMIT_FPS while the game runs
#if defined(_WIN32) || defined(PC_OPTIONS_CHECK)
extern "C" void rsx_d3d12_allow_vsync_change(void);         // before the backend starts
extern "C" void rsx_d3d12_set_vsync(int on);                // RSX_VSYNC while the game runs
extern "C" int rsx_d3d12_set_res_scale(const char* text);   // RSX_RES_SCALE, the same
extern "C" int rsx_d3d12_set_shadow_scale(const char* text);   // RSX_SHADOW_SCALE
extern "C" int rsx_d3d12_set_post_aa(const char* text);     // RSX_POST_AA
extern "C" void rsx_d3d12_allow_window_change(void);        // before the backend starts
extern "C" int rsx_d3d12_set_display_mode(const char* text);   // RSX_DISPLAY_MODE
extern "C" int rsx_d3d12_set_aspect(const char* text);      // RSX_ASPECT
extern "C" void rsx_d3d12_close_window(void);               // as a click on its cross
#else
static void rsx_d3d12_allow_vsync_change() {}               // the D3D12 backend is for Windows
static void rsx_d3d12_set_vsync(int) {}
static int rsx_d3d12_set_res_scale(const char*) { return 0; }
static int rsx_d3d12_set_shadow_scale(const char*) { return 0; }
static int rsx_d3d12_set_post_aa(const char*) { return 0; }
static void rsx_d3d12_allow_window_change() {}
static int rsx_d3d12_set_display_mode(const char*) { return 0; }
static int rsx_d3d12_set_aspect(const char*) { return 0; }
static void rsx_d3d12_close_window() {}
#endif

namespace pc_options {
namespace {

const char* const kSwitchNames[] = {"OFF", "ON"};
const char* const kSwitchValues[] = {"0", "1"};
const char* const kLimitNames[] = {"OFF", "30", "60", "90", "120", "144", "165"};
const char* const kLimitValues[] = {"0", "30", "60", "90", "120", "144", "165"};
// The lines of the picture, and its scale: the game draws 1280 x 720.
const char* const kLinesNames[] = {"720", "800", "1080", "1440", "2160"};   // 800: the Steam Deck
const char* const kLinesValues[] = {"1", "10/9", "1.5", "2", "3"};
const char* const kShadowNames[] = {"NORMAL", "HIGH", "ULTRA"};
const char* const kShadowValues[] = {"1", "2", "4"};
// MSAA: the two samples a pixel of the game itself. The words 0 and fxaa keep their meaning in older files.
const char* const kEdgeNames[] = {"NONE", "MSAA", "MSAA + FXAA", "FXAA"};
const char* const kEdgeValues[] = {"none", "0", "fxaa", "fxaa-only"};
const char* const kModeNames[] = {"WINDOWED", "BORDERLESS", "EXCLUSIVE"};
const char* const kModeValues[] = {"windowed", "borderless", "exclusive"};
const char* const kShapes[] = {"4:3", "16:10", "16:9", "21:9", "32:9"};
const char* const kPlaceNames[] = {"MIDDLE", "EDGES"};
const char* const kPlaceValues[] = {"middle", "edges"};

const Option kOptions[] = {
    {"VSYNC", "vsync", "RSX_VSYNC", kSwitchNames, kSwitchValues, 2, 1,
     [](const char* value) { rsx_d3d12_set_vsync(*value == '1'); }},
    {"FPS LIMIT", "fps_limit", "GCM_FLIP_LIMIT_FPS", kLimitNames, kLimitValues, 7, 0,
     [](const char* value) { cellGcm_set_flip_limit_fps(static_cast<unsigned>(std::atoi(value))); }},
    {"RESOLUTION", "resolution", "RSX_RES_SCALE", kLinesNames, kLinesValues, 5, 0,
     [](const char* value) { rsx_d3d12_set_res_scale(value); }},
    {"SHADOWS", "shadows", "RSX_SHADOW_SCALE", kShadowNames, kShadowValues, 3, 0,
     [](const char* value) { rsx_d3d12_set_shadow_scale(value); }},
    {"ANTI-ALIASING", "anti_aliasing", "RSX_POST_AA", kEdgeNames, kEdgeValues, 4, 0,
     [](const char* value) { rsx_d3d12_set_post_aa(value); }},
    {"DISPLAY MODE", "display_mode", "RSX_DISPLAY_MODE", kModeNames, kModeValues, 3, 0,
     [](const char* value) { rsx_d3d12_set_display_mode(value); }},
    {"ASPECT RATIO", "aspect_ratio", "RSX_ASPECT", kShapes, kShapes, 5, 2,
     [](const char* value) { rsx_d3d12_set_aspect(value); }},
    {"HUD", "hud", "MS_HUD_PLACE", kPlaceNames, kPlaceValues, 2, 0,
     [](const char* value) { hud_place::choose(value); }},
};
constexpr int kCount = static_cast<int>(sizeof kOptions / sizeof *kOptions);

// The presets on a Steam Deck: Steam sets SteamDeck=1 for a game that it starts there. The screen
// has 1280 x 800 pixels, and a race runs at 30 frames a second with one finished frame in reserve.
struct Preset { const char* variable; const char* value; };
const Preset kDeck[] = {
    {"GCM_FLIP_LIMIT_FPS", "30"}, {"RSX_RES_SCALE", "10/9"}, {"RSX_DISPLAY_MODE", "borderless"}, {"RSX_ASPECT", "16:10"},
    // Switches without a word in the menu.
    {"GCM_FLIP_LIMIT_RESERVE", "1"},
    {"RSX_VC_CACHE_MB", "1024"},          // the vertex cache grows in a race otherwise, and that stops the picture for 0.1 s
    {"RSX_VC_CACHE_GPU_UPLOAD", "0"},     // the graphics memory of its own is only 1 GB
    {"MS_HAVOK_WAIT", "1"},               // threads that wait inside a physics step sleep: all eight are needed
};

int chosen[kCount];        // index into names and values; -1: the launcher set a value that is not in the list
int saved[kCount];         // what the file keeps: the choices of the player, without the values of the launcher
std::string file;

int find(const Option& option, const char* value) {
    for (int i = 0; i < option.count; ++i) if (!std::strcmp(option.values[i], value)) return i;
    return -1;
}

void set_variable(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

void deck_presets() {
    const char* const device = std::getenv("SteamDeck");
    if (!device || std::strcmp(device, "1")) return;
    for (const Preset& preset : kDeck) {
        int i = 0;
        while (i < kCount && std::strcmp(kOptions[i].variable, preset.variable)) ++i;
        const char* const given = std::getenv(preset.variable);
        if (i < kCount) chosen[i] = find(kOptions[i], preset.value);
        else if (!given || !*given) set_variable(preset.variable, preset.value);
    }
    std::fputs("[pc-options] Steam Deck: its own presets\n", stderr);
}

void read_file() {
    std::FILE* in = std::fopen(file.c_str(), "rb");
    if (!in) return;   // the first start
    char line[128];
    while (std::fgets(line, sizeof line, in)) {
        line[std::strcspn(line, "\r\n")] = 0;
        char* const value = std::strchr(line, '=');
        if (!value) continue;
        *value = 0;
        for (int i = 0; i < kCount; ++i) {
            if (std::strcmp(kOptions[i].key, line)) continue;
            const int index = find(kOptions[i], value + 1);
            if (index >= 0) chosen[i] = index;
            else std::fprintf(stderr, "[pc-options] %s: %s=%s is not a choice\n", file.c_str(), line, value + 1);
        }
    }
    std::fclose(in);
}

// A new file takes the place of the old one, so a crash never leaves half of it.
void write_file() {
    const std::string fresh = file + ".new";
    std::FILE* out = std::fopen(fresh.c_str(), "wb");
    bool good = out != nullptr;
    for (int i = 0; good && i < kCount; ++i)
        good = std::fprintf(out, "%s=%s\n", kOptions[i].key, kOptions[i].values[saved[i]]) > 0;
    if (out) good = std::fclose(out) == 0 && good;
#ifdef _WIN32
    if (good) std::remove(file.c_str());   // rename does not replace a file on Windows
#endif
    if (!good || std::rename(fresh.c_str(), file.c_str()))
        std::fprintf(stderr, "[pc-options] cannot write %s; the choice holds for this run\n", file.c_str());
}

}  // namespace

bool enabled() { return !file.empty(); }
int count() { return kCount; }

void load() {
    const char* const path = std::getenv("MS_PC_OPTIONS");
    file = path ? path : "";
    if (!enabled()) return;
    rsx_d3d12_allow_vsync_change();
    rsx_d3d12_allow_window_change();
    for (int i = 0; i < kCount; ++i) chosen[i] = kOptions[i].preset;
    deck_presets();
    read_file();
    std::memcpy(saved, chosen, sizeof saved);
    for (int i = 0; i < kCount; ++i) {
        const char* const given = std::getenv(kOptions[i].variable);
        if (given && *given) chosen[i] = find(kOptions[i], given);
        else set_variable(kOptions[i].variable, kOptions[i].values[chosen[i]]);
        char line[64];
        text(i, line, sizeof line);
        std::fprintf(stderr, "[pc-options] %s%s\n", line, given && *given ? " (from the launcher)" : "");
    }
}

void text(int option, char* out, std::size_t size) {
    const Option& o = kOptions[option];
    const char* const given = std::getenv(o.variable);
    std::snprintf(out, size, "%s %s", o.label, chosen[option] >= 0 ? o.names[chosen[option]] : given ? given : "");
}

void next(int option) {
    const Option& o = kOptions[option];
    saved[option] = chosen[option] = (chosen[option] + 1) % o.count;
    o.apply(o.values[chosen[option]]);
    write_file();
}

void quit() {
    std::fputs("[pc-options] QUIT TO DESKTOP\n", stderr);
    rsx_d3d12_close_window();
}

}  // namespace pc_options

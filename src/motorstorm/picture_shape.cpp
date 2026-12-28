// A picture with another shape than 16:9 (RSX_ASPECT, ASPECT RATIO in PC OPTIONS).
//
// In each frame the game asks evo::kernel::GetSysAspectRatio for the shape of the screen, and its cameras follow. On a
// wider one the camera of the race sees more at both sides, and the one of the HUD and the menus shows its scenes in
// the middle, in their size. Culling, shadows, lens flares and the dirt on the lens take the shape from the same place.
//
// A narrower screen is a thing that the game knows, a television of 4:3: the menus stay 16:9 between black bars, the
// race fills the screen, and below 1.4 its HUD has a scene of its own (osd_sd), chosen when the race loads.
//
// On a wider one two layers are flat and would become wider with the picture: the texts and boxes of the interface, one
// Prim2D that counts the pixels of a 16:9 screen, and the videos. Both keep their shape in the middle here. Only a box
// over the whole width stays one, because such a box darkens or closes the whole picture.
#include "ppu_recomp.h"

#include <cstdint>
#include <cstring>

#if defined(_WIN32) || defined(PICTURE_SHAPE_CHECK)
extern "C" float rsx_d3d12_picture_aspect(void);   // 0: the picture has the shape of the title's display
#else
static float rsx_d3d12_picture_aspect() { return 0.0f; }   // the D3D12 backend is for Windows
#endif
extern "C" thread_local void (*g_trampoline_fn)(void*);
extern "C" uint8_t* vm_base;

void game_original_sys_aspect_ratio(ppu_context*);   // evo::kernel::GetSysAspectRatio()
void game_original_prim2d_point(ppu_context*);       // Prim2D::NormaliseCoord(float4&): a point in pixels becomes one from -1 to 1
void game_original_prim2d_rect(ppu_context*);        // Prim2D::DrawRect(const float4&, const float4&, 4 colours)
void game_original_prim2d_scissor(ppu_context*);     // Prim2D::SetScissorWindow(x, y, width, height)
void game_original_prim2d_corners(ppu_context*);     // Prim2D::DrawSprite(4 corners from -1 to 1, colour): the videos

namespace {

constexpr std::uint32_t kRenderCallbacks = 0x10138D50;               // g_pRenderCallbackManager
constexpr std::uint32_t kCallbacksPrim = 0x18, kPrimPixel = 0x44;    // its Prim2D; one through the width of the screen in pixels
constexpr float kScreen = 16.0f / 9.0f;

thread_local bool whole_width;   // DrawRect draws a box over the whole width

std::uint32_t load(std::uint32_t address) {
    const std::uint8_t* const p = vm_base + address;
    return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3];
}
float load_float(std::uint32_t address) {
    const std::uint32_t bits = load(address);
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}
void store_float(std::uint32_t address, float value) {
    std::uint32_t bits;
    std::memcpy(&bits, &value, sizeof bits);
    for (int i = 0; i < 4; ++i) vm_base[address + i] = static_cast<std::uint8_t>(bits >> (24 - 8 * i));
}
void complete_calls(ppu_context* context) {
    while (g_trampoline_fn) {
        const auto next = g_trampoline_fn;
        g_trampoline_fn = nullptr;
        next(context);
    }
}
// The part of the width that a 16:9 screen takes in the middle of a wider picture, else 1.
float middle() {
    const float aspect = rsx_d3d12_picture_aspect();
    return aspect > kScreen ? kScreen / aspect : 1.0f;
}
// The interface of the game draws with the Prim2D of the callback manager. Others draw into textures.
bool of_interface(std::uint32_t prim) {
    const std::uint32_t manager = load(kRenderCallbacks);
    return manager && prim == load(manager + kCallbacksPrim);
}

}  // namespace

void motorstorm_sys_aspect_ratio(ppu_context* context) {
    game_original_sys_aspect_ratio(context);
    const float aspect = rsx_d3d12_picture_aspect();
    if (aspect > 0.0f) context->fpr[1] = aspect;
}

void motorstorm_prim2d_point(ppu_context* context) {
    const std::uint32_t prim = static_cast<std::uint32_t>(context->gpr[3]), point = static_cast<std::uint32_t>(context->gpr[4]);
    game_original_prim2d_point(context);
    const float part = middle();
    if (part < 1.0f && !whole_width && of_interface(prim)) store_float(point, load_float(point) * part);
}

void motorstorm_prim2d_rect(ppu_context* context) {
    const std::uint32_t prim = static_cast<std::uint32_t>(context->gpr[3]);
    const std::uint32_t first = static_cast<std::uint32_t>(context->gpr[4]), last = static_cast<std::uint32_t>(context->gpr[5]);
    whole_width = load_float(first) <= 0.0f && (load_float(last) + 1.0f) * load_float(prim + kPrimPixel) >= 1.0f;
    game_original_prim2d_rect(context);
    complete_calls(context);
    whole_width = false;
}

void motorstorm_prim2d_scissor(ppu_context* context) {
    const std::uint32_t prim = static_cast<std::uint32_t>(context->gpr[3]);
    const float part = middle();
    if (part < 1.0f && of_interface(prim)) {
        const float x = static_cast<float>(context->fpr[1]), width = static_cast<float>(context->fpr[3]), screen = 1.0f / load_float(prim + kPrimPixel);
        if (x > 0.0f || x + width < screen) {   // else it is open over the whole width
            context->fpr[1] = x * part + screen * (1.0f - part) / 2.0f;
            context->fpr[3] = width * part;
        }
    }
    game_original_prim2d_scissor(context);
}

void motorstorm_prim2d_corners(ppu_context* context) {
    const float part = middle();
    if (part == 1.0f) {
        game_original_prim2d_corners(context);
        return;
    }
    std::uint32_t corner[4];
    float x[4];
    for (int i = 0; i < 4; ++i) {
        corner[i] = static_cast<std::uint32_t>(context->gpr[4 + i]);
        x[i] = load_float(corner[i]);
    }
    for (int i = 0; i < 4; ++i) store_float(corner[i], x[i] * part);
    game_original_prim2d_corners(context);
    complete_calls(context);
    for (int i = 0; i < 4; ++i) store_float(corner[i], x[i]);
}

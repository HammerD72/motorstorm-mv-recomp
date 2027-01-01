// MOTION BLUR and SCREEN SHAKE: what the switches of camera_motion.h do in the game.
//
// The post effects write how far each pixel moved since the last frame: first one quad for the movement of the camera, from
// its view matrix of now and the one before, and then the objects that move on their own. The next pass smears the picture
// along these distances. With MOTION BLUR OFF the quad gets the view matrix of now for both, and the objects stay out, so
// no pixel moved. The passes themselves have to run: they also make the small copy of the picture that the screens beside
// the track show.
//
// The shake of the hits, the crashes and the boost reaches the camera in one function, ShakeCam: it tilts the matrix of the
// camera. With SCREEN SHAKE OFF it does not run. The state of the shake goes on (camera_shake.cpp), because the effects of
// a crash read it too.
#include "camera_motion.h"
#include "guest_call.h"

#include <array>
#include <cstdint>
#include <cstring>

void game_original_blur_camera(ppu_context*);     // MotionBlurVelocitySetup::PassSetup(RenderSystem&, Technique&) const
void game_original_blur_object(ppu_context*);     // MotionBlurVelocityRCX::Execute(const Renderable&)
void game_original_camera_shaken(ppu_context*);   // CameraShake::ShakeCam(float4x4&, const CameraShakeParameters&) const

namespace {
constexpr std::uint32_t kView = 0x10, kViewBefore = 0xB0;   // RenderSystem: its View, and the view matrix of the last frame
constexpr std::uint32_t kViewMatrix = 0xB0;                 // View

// The view matrix of the last frame is the one of now, as long as this lives.
class NoMovement {
public:
    explicit NoMovement(std::uint32_t system) : place_(vm_base + system + kViewBefore) {
        std::memcpy(before_.data(), place_, before_.size());
        std::memmove(place_, vm_base + guest::load(system + kView) + kViewMatrix, before_.size());
    }
    NoMovement(const NoMovement&) = delete;
    NoMovement& operator=(const NoMovement&) = delete;
    ~NoMovement() { std::memcpy(place_, before_.data(), before_.size()); }

private:
    std::uint8_t* place_;
    std::array<std::uint8_t, 64> before_;
};
}  // namespace

void motorstorm_blur_camera(ppu_context* context) {
    const auto system = static_cast<std::uint32_t>(context->gpr[4]);
    if (camera_motion::blur.on() || !guest::load(system + kView)) {
        game_original_blur_camera(context);
        return;
    }
    const NoMovement still(system);
    game_original_blur_camera(context);
    guest::complete_calls(context);
}

void motorstorm_blur_object(ppu_context* context) {
    if (camera_motion::blur.on()) game_original_blur_object(context);
}

void motorstorm_camera_shaken(ppu_context* context) {
    if (camera_motion::shake.on()) game_original_camera_shaken(context);
}

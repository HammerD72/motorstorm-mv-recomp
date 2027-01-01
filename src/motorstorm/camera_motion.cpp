// MOTION BLUR and SCREEN SHAKE: what the switches of camera_motion.h do in the game.
//
// CameraSystem::Update tells its camera in each frame whether the picture blurs. The post effects read this byte and leave
// the filter out when it is 0. So with MOTION BLUR OFF the camera always gets a 0, and the next frame with ON gets the
// byte of the game again.
//
// The shake of the hits, the crashes and the boost reaches the camera in one function, ShakeCam: it tilts the matrix of the
// camera. With SCREEN SHAKE OFF it does not run. The state of the shake goes on (camera_shake.cpp), because the effects of
// a crash read it too.
#include "camera_motion.h"
#include "ppu_recomp.h"

#include <cstdint>

extern "C" uint8_t* vm_base;
void game_original_camera_blur(ppu_context*);     // Camera::SetupCameraMotionBlur(const MotionBlurSettings&)
void game_original_camera_shaken(ppu_context*);   // CameraShake::ShakeCam(float4x4&, const CameraShakeParameters&) const

namespace {
constexpr std::uint32_t kBlurs = 0xD0;   // Camera: MotionBlurSettings, one byte
}

void motorstorm_camera_blur(ppu_context* context) {
    const auto camera = static_cast<std::uint32_t>(context->gpr[3]);
    game_original_camera_blur(context);
    if (!camera_motion::blur.on()) vm_base[camera + kBlurs] = 0;
}

void motorstorm_camera_shaken(ppu_context* context) {
    if (camera_motion::shake.on()) game_original_camera_shaken(context);
}

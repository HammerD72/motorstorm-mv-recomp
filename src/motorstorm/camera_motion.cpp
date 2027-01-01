// MOTION BLUR and SCREEN SHAKE: what the switches of camera_motion.h do in the game.
//
// The update of the world sets one strength of the blur for each frame. The pass that writes the movement of each pixel
// multiplies with it, for the camera and for the vehicles. So with MOTION BLUR OFF the strength is 0 and nothing blurs. The
// filter itself has to run: the same pass makes the small copy of the picture that the screens beside the track show.
//
// The shake of the hits, the crashes and the boost reaches the camera in one function, ShakeCam: it tilts the matrix of the
// camera. With SCREEN SHAKE OFF it does not run. The state of the shake goes on (camera_shake.cpp), because the effects of
// a crash read it too.
#include "camera_motion.h"
#include "ppu_recomp.h"

void game_original_blur_strength(ppu_context*);   // Environment::MotionBlurScalarSet(float)
void game_original_camera_shaken(ppu_context*);   // CameraShake::ShakeCam(float4x4&, const CameraShakeParameters&) const

void motorstorm_blur_strength(ppu_context* context) {
    if (!camera_motion::blur.on()) context->fpr[1] = 0.0;
    game_original_blur_strength(context);
}

void motorstorm_camera_shaken(ppu_context* context) {
    if (camera_motion::shake.on()) game_original_camera_shaken(context);
}

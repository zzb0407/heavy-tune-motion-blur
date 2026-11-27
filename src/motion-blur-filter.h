#pragma once

#include <obs-module.h>
#include <graphics/graphics.h>

#ifdef __cplusplus
extern "C" {
#endif

struct motion_blur_filter {
	obs_source_t *source;
	gs_texrender_t *texrender_prev; // previous blended output (read-only this frame)
	gs_texrender_t *texrender_cur;  // current input frame
	gs_texrender_t *texrender_out;  // this frame's blended output (write-only this frame)
	gs_effect_t *effect;

	// Parameters (from OBS properties)
	double blur_amount;      // 0.0 - 1.0, how much previous frame is kept
	double shutter_degrees;  // 90 - 360, simulated exposure
	double motion_threshold; // 0.0 - 0.2, ignore tiny changes (static UI/text)
	double decay;            // 0.5 - 0.99, how fast trails fade
	bool only_when_moving;

	uint32_t width;
	uint32_t height;
	bool first_frame;
};

void motion_blur_filter_register(void);

#ifdef __cplusplus
}
#endif

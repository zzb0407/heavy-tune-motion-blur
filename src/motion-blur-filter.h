#pragma once

#include <obs-module.h>
#include <graphics/graphics.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FLOW_LEVELS 3
#define TIMING_SAMPLES 120

struct motion_blur_filter {
	obs_source_t *source;
	gs_texrender_t *texrender_prev; // previous blended output (fallback path)
	gs_texrender_t *texrender_cur;  // current input frame
	gs_texrender_t *texrender_out;  // final output
	gs_texrender_t *texrender_prev_in; // previous input frame (trail sampling)
	gs_texrender_t *gray_cur[FLOW_LEVELS]; // gray pyramid, current (1/4, 1/8, 1/16)
	gs_texrender_t *gray_prev[FLOW_LEVELS]; // gray pyramid, previous frame
	gs_texrender_t *flow[FLOW_LEVELS]; // LK flow pyramid (RGBA16F), shared scratch
	gs_texrender_t *flow_fwd; // forward flow at level 0 (RGBA16F)
	gs_texrender_t *flow_dil; // dilated backward flow at level 0 (RGBA16F)
	gs_texrender_t *cut_tex;  // 1x1 scene-cut score (RGBA)
	gs_stagesurf_t *cut_stage; // 1x1 staging surface for cut-score readback

	// v1.0.8: ground-truth content verification. The v1.0.7
	// real-machine §0 failure proved that "passes executed" and
	// "rendered count grew" can all be true while the screen is
	// black, and that the Blur GPU timer reads ~0.00 ms while the
	// output is black. Throttled stage-surface readbacks sample the
	// capture and the final output; a proven-black processed output
	// latches raw-frame delivery via obs_source_process_filter_end().
	gs_stagesurf_t *out_stage; // staging surface, final output
	gs_stagesurf_t *cur_stage; // staging surface, capture
	uint32_t stage_w; // size the staging surfaces were created at
	uint32_t stage_h;
	bool out_staged; // output was staged, readback pending
	bool cur_staged; // capture was staged, readback pending
	bool content_check_available; // staging surfaces created OK
	bool content_check_warn_logged; // staging-failure warning logged
	bool output_black_latched; // last check proved the output black
	bool capture_black_latched; // last check proved the capture black
	bool output_verified; // at least one check found non-black output
	bool output_verified_logged; // one-time runtime-proof log
	bool capture_verified_logged; // one-time capture-proof log
	bool raw_latch_logged; // throttled "delivering raw" log flag
	float last_out_max_luma; // max sampled luma, last output check
	float last_out_mean_luma;
	float last_cur_max_luma; // max sampled luma, last capture check
	float last_cur_mean_luma;
	// Per-stage execution flags from the last processed run
	// (for the throttled diagnostics log).
	bool diag_pyramid_ok;
	bool diag_flow_ok;
	bool diag_blur_ok;
	bool diag_fallback_ok;
	bool diag_draw_ok; // draw_raw_once actually drew a sprite
	gs_effect_t *effect;

	// GPU timestamp queries (flow section + blur pass) and the
	// timestamp-frequency source. Ticks convert to ms with timer_freq.
	gs_timer_t *timer_flow;
	gs_timer_t *timer_blur;
	gs_timer_range_t *timer_range;
	uint64_t timer_freq; // ticks per second, 0 = not known yet
	double flow_ms[TIMING_SAMPLES];
	double blur_ms[TIMING_SAMPLES];
	int flow_index;
	int flow_count;
	int blur_index;
	int blur_count;

	// Effect parameters, looked up once at creation. A NULL entry
	// means the effect file does not declare that uniform.
	gs_eparam_t *p_image;
	gs_eparam_t *p_image2;
	gs_eparam_t *p_prev_out;
	gs_eparam_t *p_flow;
	gs_eparam_t *p_flow_fwd;
	gs_eparam_t *p_cut_tex;
	gs_eparam_t *p_texel_x;
	gs_eparam_t *p_texel_y;
	gs_eparam_t *p_use_init;
	gs_eparam_t *p_blur;
	gs_eparam_t *p_shutter;
	gs_eparam_t *p_threshold;
	gs_eparam_t *p_decay;
	gs_eparam_t *p_only_moving;
	gs_eparam_t *p_debug;
	gs_eparam_t *p_taps;
	gs_eparam_t *p_first_frame;

	// Parameters (from OBS properties)
	double blur_amount;      // 0.0 - 1.0, global blur strength
	double shutter_degrees;  // 90 - 360, blur length = |flow| * angle / 360
	double motion_threshold; // px/frame, flow magnitude below this stays sharp
	double decay;            // 0.5 - 0.99, fallback path only
	bool only_when_moving;
	int debug_mode;       // 0 off, 1 original, 2 frame diff, 3 flow, 4 blurred
	int sampling_quality; // 0 low (4 taps), 1 med (8), 2 high (12), 3 ultra (16)

	uint32_t width;
	uint32_t height;
	uint32_t pyr_w[FLOW_LEVELS];
	uint32_t pyr_h[FLOW_LEVELS];
	bool first_frame;
	bool reset_pending; // cut detected last frame: reset history now
	bool flow_available; // false -> temporal-accumulation fallback (logged)
	bool flow_first_logged; // one-time runtime proof log (v1.0.6)
	bool fallback_logged;
	bool effect_unavailable_logged; // "effect unavailable" warning logged once
	bool cut_staged; // a cut score has been staged for readback

	uint64_t frame_counter;
	uint64_t frames_rendered;
	uint64_t frames_skipped;
};

void motion_blur_filter_register(void);

#ifdef __cplusplus
}
#endif

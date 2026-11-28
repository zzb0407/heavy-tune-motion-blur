// heavy-tune-motion-blur — Real-time Motion Blur filter for OBS Studio
// v1.0.7: CI-only change (the smoke-test job now runs even when the
// Ubuntu package step fails); no C++ changes since v1.0.6.
// v1.0.6: the 8 independent-review items + the black-screen audit.
//   * draw_pass() disables blending + clears the target and returns
//     true only if a shader pass actually executed (no more
//     black/empty texrender drawn as if it were a frame).
//   * Exactly one screen draw per frame: end() is no longer called
//     on any path that draws processed output (it double-composited
//     semi-transparent sources); every failure falls through to a
//     safety net that draws the captured raw frame once.
//   * First-frame history is substituted with the current frame
//     explicitly (the old NULL check could not detect an unwritten
//     texture object), so the blur trail can never sample black.
//   * GPU timers are optional and no longer gate the flow pipeline.
//   * Transparent pixels carry no flow (alpha-weighted luma, flow
//     alpha channel, Dilate skips transparent pixels) and the
//     fallback no longer interpolates alpha.
//   * "flow pipeline initialized" is labelled init-only; a one-time
//     runtime log fires when flow first completes a frame.
//
// v1.0.4: dense optical flow (HLSL pyramid Lucas-Kanade, original
// implementation) + vector-guided temporal sampling.
//
// v1.0.4 fixes (see BUILD-TEST-REPORT-1.0.4.md):
//   * motion-blur.effect now declares `uniform float4x4 ViewProj;`
//     (v1.0.3 failed to compile all six techniques on OBS 33.0.3 with
//     X3004 undeclared identifier 'ViewProj').
//   * Null-effect render path is now explicit: when the custom effect
//     failed to load the filter draws the captured raw frame itself
//     with the default effect and logs "effect unavailable — showing
//     raw frame". (v1.0.6 supersedes the v1.0.4 wording "end() is
//     always called": end() is now only the last-resort raw draw when
//     no frame was captured at all — see the exactly-one-draw rule in
//     filter_video_render.)
//   * The gray pyramid is built only on the flow path, so a pyramid
//     failure can never block the temporal fallback.
//
// Pipeline per frame (shaders in data/motion-blur.effect):
//   1. capture the source into texrender_cur
//   2. build a 3-level grayscale pyramid (1/4, 1/8, 1/16) for the
//      current frame (and the previous frame on the first frame)
//   3. Lucas-Kanade solve, coarse-to-fine, BACKWARD flow (current ->
//      previous) and FORWARD flow (previous -> current), one solve per
//      level per direction
//   4. dilate the backward flow (max-magnitude 9x9) so trails extend
//      past object silhouettes
//   5. scene-cut score (1x1): mean LK residual + mean gray difference
//   6. vector-guided sampling: N taps along each pixel's flow vector
//      from the PREVIOUS frame, span = |flow| * shutter / 360
//   7. draw the result to screen; swap history buffers
//
// The old temporal-accumulation blend survives ONLY as the fallback
// path (technique "Fallback") when the flow pipeline cannot run, and
// per-pixel when a flow vector is invalid. It is never presented as
// flow output: the fallback logs a warning once and the properties
// panel says so.
//
// Stage 0 fixes (kept): the output renders into a separate
// texrender_out, never into a texrender being sampled. The v1.0.4 rule
// "end() is called with the default effect passed into video_render,
// never with the unset-param blur effect" still holds for the one
// remaining end() call (the last-resort raw draw); v1.0.6 adds the
// exactly-one-draw rule — end() is NOT called on any path that draws
// processed output.

#include "motion-blur-filter.h"

#include <obs.h>
#include <util/dstr.h>

#define SETTING_BLUR_AMOUNT "blur_amount"
#define SETTING_SHUTTER "shutter_degrees"
#define SETTING_THRESHOLD "motion_threshold"
#define SETTING_DECAY "decay"
#define SETTING_ONLY_MOVING "only_when_moving"
#define SETTING_DEBUG_MODE "debug_mode"
#define SETTING_SAMPLING_QUALITY "sampling_quality"

#define LOG_TAG "[heavy-tune-motion-blur]"
#define CUT_RESET_THRESHOLD 0.25f
#define TIMING_LOG_EVERY 600

static int quality_to_taps(int q)
{
	switch (q) {
	case 0:
		return 4;
	case 2:
		return 12;
	case 3:
		return 16;
	case 1:
	default:
		return 8;
	}
}

static void set_tex(gs_eparam_t *p, gs_texture_t *tex)
{
	if (p && tex)
		gs_effect_set_texture(p, tex);
}

static void set_float(gs_eparam_t *p, float v)
{
	if (p)
		gs_effect_set_float(p, v);
}

// Draw one fullscreen pass into a texrender. Returns true ONLY if at
// least one shader pass actually executed (v1.0.6, item 3 — the old
// code returned true unconditionally, so a technique that never ran
// left a black/empty texrender behind and the caller drew it to the
// screen as if it were a real frame).
//
// Offscreen write state (v1.0.6, item 1): the target is cleared and
// drawn with blending DISABLED. PSLK/PSDilate output alpha 0, which
// under OBS's default SRCALPHA/INVSRCALPHA blending
// (libobs/graphics/graphics.c: the default blend state) writes
// nothing — the flow textures would stay uninitialized/stale and Blur
// would read garbage. With blending off the shader output is written
// verbatim. (OBS's own filter begin() does the same: blend push +
// vec4_zero clear — libobs/obs-source.c.)
static bool draw_pass(gs_texrender_t *target, uint32_t w, uint32_t h,
		      gs_effect_t *fx, const char *tech,
		      gs_texture_t *sprite)
{
	gs_texrender_reset(target);
	if (!gs_texrender_begin(target, w, h))
		return false;
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
	struct vec4 clear_color;
	vec4_zero(&clear_color);
	gs_blend_state_push();
	gs_enable_blending(false);
	gs_clear(GS_CLEAR_COLOR, &clear_color, 0.0f, 0);
	bool ran = false;
	while (gs_effect_loop(fx, tech)) {
		gs_draw_sprite(sprite, 0, w, h);
		ran = true;
	}
	gs_enable_blending(true);
	gs_blend_state_pop();
	gs_texrender_end(target);
	if (!ran) {
		blog(LOG_ERROR,
		     LOG_TAG
		     " draw_pass: technique '%s' executed zero passes",
		     tech);
	}
	return ran;
}

// Draw a texture to the screen exactly once with the default effect
// (the single-draw passthrough / safety net, v1.0.6 item 2).
static void draw_raw_once(gs_texture_t *tex, uint32_t width,
			  uint32_t height)
{
	gs_effect_t *def = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	while (gs_effect_loop(def, "Draw")) {
		gs_draw_sprite(tex, 0, width, height);
	}
}

// Small insertion sort for percentile computation (n <= 120).
static double percentile_of(const double *vals, int n, double p)
{
	if (n <= 0)
		return 0.0;
	double sorted[TIMING_SAMPLES];
	for (int i = 0; i < n; i++)
		sorted[i] = vals[i];
	for (int i = 1; i < n; i++) {
		double key = sorted[i];
		int j = i - 1;
		while (j >= 0 && sorted[j] > key) {
			sorted[j + 1] = sorted[j];
			j--;
		}
		sorted[j + 1] = key;
	}
	int idx = (int)(p * (double)(n - 1));
	if (idx < 0)
		idx = 0;
	if (idx >= n)
		idx = n - 1;
	return sorted[idx];
}

// Collect one completed GPU timer sample into its ring buffer.
// Returns false when the data is not ready yet or unusable.
static bool collect_timer(struct motion_blur_filter *f, gs_timer_t *timer,
			  double *ring, int *index, int *count)
{
	uint64_t ticks = 0;
	if (!timer || !gs_timer_get_data(timer, &ticks))
		return false;
	if (f->timer_freq == 0)
		return false; // timestamp frequency not known yet
	double ms = (double)ticks * 1000.0 / (double)f->timer_freq;
	ring[*index] = ms;
	*index = (*index + 1) % TIMING_SAMPLES;
	if (*count < TIMING_SAMPLES)
		(*count)++;
	return true;
}

static void collect_timing(struct motion_blur_filter *f)
{
	// Timestamp frequency: the range yields it once its queries
	// complete; until then GPU times stay in raw ticks and samples
	// are dropped (the stats log says so).
	if (f->timer_freq == 0 && f->timer_range) {
		bool disjoint = false;
		uint64_t freq = 0;
		if (gs_timer_range_get_data(f->timer_range, &disjoint,
					    &freq) &&
		    !disjoint && freq > 0) {
			f->timer_freq = freq;
			blog(LOG_INFO,
			     LOG_TAG " GPU timer frequency: %llu ticks/s",
			     (unsigned long long)freq);
		}
	}
	collect_timer(f, f->timer_flow, f->flow_ms, &f->flow_index,
		      &f->flow_count);
	collect_timer(f, f->timer_blur, f->blur_ms, &f->blur_index,
		      &f->blur_count);
}

static void log_timing_stats(struct motion_blur_filter *f)
{
	if (f->flow_count < 10 || f->blur_count < 10) {
		blog(LOG_INFO,
		     LOG_TAG
		     " GPU timing warming up (flow %d samples, blur %d samples, freq %s)",
		     f->flow_count, f->blur_count,
		     f->timer_freq ? "known" : "unknown");
		return;
	}
	blog(LOG_INFO,
	     LOG_TAG
	     " GPU timing %ux%u: flow P50 %.2f ms P95 %.2f ms | blur P50 %.2f ms P95 %.2f ms | frames %llu rendered %llu skipped %llu",
	     f->width, f->height,
	     percentile_of(f->flow_ms, f->flow_count, 0.5),
	     percentile_of(f->flow_ms, f->flow_count, 0.95),
	     percentile_of(f->blur_ms, f->blur_count, 0.5),
	     percentile_of(f->blur_ms, f->blur_count, 0.95),
	     (unsigned long long)f->frame_counter,
	     (unsigned long long)f->frames_rendered,
	     (unsigned long long)f->frames_skipped);
}

static const char *filter_get_name(void *unused)
{
	(void)unused;
	return obs_module_text("MotionBlur");
}

static void filter_destroy(void *data)
{
	struct motion_blur_filter *f =
		(struct motion_blur_filter *)data;
	if (!f)
		return;
	obs_enter_graphics();
	if (f->effect)
		gs_effect_destroy(f->effect);
	if (f->texrender_prev)
		gs_texrender_destroy(f->texrender_prev);
	if (f->texrender_cur)
		gs_texrender_destroy(f->texrender_cur);
	if (f->texrender_out)
		gs_texrender_destroy(f->texrender_out);
	if (f->texrender_prev_in)
		gs_texrender_destroy(f->texrender_prev_in);
	for (int i = 0; i < FLOW_LEVELS; i++) {
		if (f->gray_cur[i])
			gs_texrender_destroy(f->gray_cur[i]);
		if (f->gray_prev[i])
			gs_texrender_destroy(f->gray_prev[i]);
		if (f->flow[i])
			gs_texrender_destroy(f->flow[i]);
	}
	if (f->flow_fwd)
		gs_texrender_destroy(f->flow_fwd);
	if (f->flow_dil)
		gs_texrender_destroy(f->flow_dil);
	if (f->cut_tex)
		gs_texrender_destroy(f->cut_tex);
	if (f->cut_stage)
		gs_stagesurface_destroy(f->cut_stage);
	if (f->timer_flow)
		gs_timer_destroy(f->timer_flow);
	if (f->timer_blur)
		gs_timer_destroy(f->timer_blur);
	if (f->timer_range)
		gs_timer_range_destroy(f->timer_range);
	obs_leave_graphics();
	bfree(f);
}

static void filter_update(void *data, obs_data_t *settings)
{
	struct motion_blur_filter *f =
		(struct motion_blur_filter *)data;

	f->blur_amount = obs_data_get_double(settings, SETTING_BLUR_AMOUNT);
	f->shutter_degrees = obs_data_get_double(settings, SETTING_SHUTTER);
	f->motion_threshold =
		obs_data_get_double(settings, SETTING_THRESHOLD);
	f->decay = obs_data_get_double(settings, SETTING_DECAY);
	f->only_when_moving =
		obs_data_get_bool(settings, SETTING_ONLY_MOVING);
	f->debug_mode = (int)obs_data_get_int(settings, SETTING_DEBUG_MODE);
	f->sampling_quality =
		(int)obs_data_get_int(settings, SETTING_SAMPLING_QUALITY);

	blog(LOG_INFO,
	     LOG_TAG
	     " update: blur=%.2f shutter=%.0f threshold=%.2f px/frame decay=%.2f only_when_moving=%d debug=%d taps=%d",
	     f->blur_amount, f->shutter_degrees, f->motion_threshold,
	     f->decay, f->only_when_moving ? 1 : 0, f->debug_mode,
	     quality_to_taps(f->sampling_quality));
}

// Look up one effect parameter, warning when it is missing.
static gs_eparam_t *find_param(gs_effect_t *fx, const char *name,
			       bool *any_missing)
{
	gs_eparam_t *p = gs_effect_get_param_by_name(fx, name);
	if (!p) {
		*any_missing = true;
		blog(LOG_WARNING, LOG_TAG " effect parameter missing: %s",
		     name);
	}
	return p;
}

static void cache_effect_params(struct motion_blur_filter *f)
{
	// Defensive: this is only called with a loaded effect, but a
	// NULL effect must never be dereferenced here.
	if (!f->effect) {
		f->flow_available = false;
		return;
	}
	gs_effect_t *fx = f->effect;
	bool missing = false;
	f->p_image = find_param(fx, "image", &missing);
	f->p_image2 = find_param(fx, "image2", &missing);
	f->p_prev_out = find_param(fx, "previous_output", &missing);
	f->p_flow = find_param(fx, "flow", &missing);
	f->p_flow_fwd = find_param(fx, "flow_fwd", &missing);
	f->p_cut_tex = find_param(fx, "cut_tex", &missing);
	f->p_texel_x = find_param(fx, "texel_x", &missing);
	f->p_texel_y = find_param(fx, "texel_y", &missing);
	f->p_use_init = find_param(fx, "use_init", &missing);
	f->p_blur = find_param(fx, "blur_amount", &missing);
	f->p_shutter = find_param(fx, "shutter", &missing);
	f->p_threshold = find_param(fx, "motion_threshold", &missing);
	f->p_decay = find_param(fx, "decay", &missing);
	f->p_only_moving = find_param(fx, "only_when_moving", &missing);
	f->p_debug = find_param(fx, "debug_mode", &missing);
	f->p_taps = find_param(fx, "sample_taps", &missing);
	f->p_first_frame = find_param(fx, "first_frame", &missing);
	if (missing) {
		f->flow_available = false;
		blog(LOG_WARNING,
		     LOG_TAG
		     " flow pipeline DISABLED: one or more effect parameters are missing (see warnings above); using temporal-accumulation fallback");
	}
}

static void *filter_create(obs_data_t *settings, obs_source_t *source)
{
	struct motion_blur_filter *f =
		(struct motion_blur_filter *)bzalloc(sizeof(*f));
	f->source = source;
	f->first_frame = true;
	f->flow_available = true;

	obs_enter_graphics();
	f->texrender_prev = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->texrender_cur = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->texrender_out = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->texrender_prev_in = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	for (int i = 0; i < FLOW_LEVELS; i++) {
		f->gray_cur[i] = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		f->gray_prev[i] = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		f->flow[i] = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	}
	f->flow_fwd = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	f->flow_dil = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	f->cut_tex = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->cut_stage = gs_stagesurface_create(1, 1, GS_RGBA);
	f->timer_flow = gs_timer_create();
	f->timer_blur = gs_timer_create();
	f->timer_range = gs_timer_range_create();

	// Prime the timestamp-frequency query once so its result is
	// ready on later frames.
	if (f->timer_range) {
		gs_timer_range_begin(f->timer_range);
		gs_timer_range_end(f->timer_range);
	}

	bool tex_ok = f->texrender_prev && f->texrender_cur &&
		      f->texrender_out && f->texrender_prev_in &&
		      f->flow_fwd && f->flow_dil && f->cut_tex &&
		      f->cut_stage;
	// v1.0.6 (item 7): GPU timers are OPTIONAL and must NOT gate
	// the flow pipeline. A failed timer used to disable all of flow;
	// now a missing timer only means GPU timing is not logged.
	// Every timer call site already guards NULL (gs_timer_begin/end
	// in filter_video_render, collect_timer, and the range prime
	// above), so removing the timers from tex_ok is safe.
	if (!f->timer_flow || !f->timer_blur || !f->timer_range) {
		blog(LOG_INFO,
		     LOG_TAG
		     " GPU timers unavailable — GPU timing will not be logged (flow pipeline unaffected)");
	}
	for (int i = 0; i < FLOW_LEVELS; i++) {
		tex_ok = tex_ok && f->gray_cur[i] && f->gray_prev[i] &&
			 f->flow[i];
	}
	if (!tex_ok) {
		f->flow_available = false;
		blog(LOG_WARNING,
		     LOG_TAG
		     " flow pipeline DISABLED: a texrender or stage surface failed to create; using temporal-accumulation fallback");
	}

	char *effect_path = obs_module_file("motion-blur.effect");
	if (effect_path) {
		f->effect = gs_effect_create_from_file(effect_path, NULL);
		bfree(effect_path);
	}
	if (!f->effect) {
		f->flow_available = false;
		blog(LOG_WARNING,
		     LOG_TAG " failed to load motion-blur.effect");
	} else {
		blog(LOG_INFO, LOG_TAG " effect loaded: motion-blur.effect");
		cache_effect_params(f);
	}
	obs_leave_graphics();

	blog(LOG_INFO,
	     LOG_TAG
	     " created: flow pipeline %s (initialization only — runtime proof is the 'flow first completed a frame' log line, not this line; falls back to temporal accumulation when unavailable)",
	     f->flow_available ? "initialized" : "UNAVAILABLE");

	filter_update(f, settings);
	return f;
}

static void filter_get_defaults(obs_data_t *settings)
{
	obs_data_set_default_double(settings, SETTING_BLUR_AMOUNT, 0.55);
	obs_data_set_default_double(settings, SETTING_SHUTTER, 180.0);
	// v1.0.2: threshold is now a FLOW-MAGNITUDE threshold in px/frame,
	// not the old RGB-difference threshold (old values were 0.0-0.2).
	// 1.0 px/frame keeps genuinely static pixels sharp while letting
	// slow motion blur.
	obs_data_set_default_double(settings, SETTING_THRESHOLD, 1.0);
	obs_data_set_default_double(settings, SETTING_DECAY, 0.85);
	obs_data_set_default_bool(settings, SETTING_ONLY_MOVING, true);
	obs_data_set_default_int(settings, SETTING_DEBUG_MODE, 0);
	obs_data_set_default_int(settings, SETTING_SAMPLING_QUALITY, 1);
}

static obs_properties_t *filter_get_properties(void *data)
{
	(void)data;
	obs_properties_t *props = obs_properties_create();
	obs_properties_set_flags(props, OBS_PROPERTIES_DEFER_UPDATE);

	obs_properties_add_float_slider(props, SETTING_BLUR_AMOUNT,
					obs_module_text("BlurAmount"),
					0.0, 1.0, 0.01);
	obs_properties_add_float_slider(props, SETTING_SHUTTER,
					obs_module_text("Shutter"),
					90.0, 360.0, 1.0);
	obs_properties_add_float_slider(props, SETTING_THRESHOLD,
					obs_module_text("MotionThreshold"),
					0.0, 8.0, 0.1);
	obs_property_t *list = obs_properties_add_list(
		props, SETTING_SAMPLING_QUALITY,
		obs_module_text("SamplingQuality"), OBS_COMBO_TYPE_LIST,
		OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(list,
				  obs_module_text("SamplingQuality.Low"), 0);
	obs_property_list_add_int(list,
				  obs_module_text("SamplingQuality.Medium"),
				  1);
	obs_property_list_add_int(list,
				  obs_module_text("SamplingQuality.High"), 2);
	obs_property_list_add_int(list,
				  obs_module_text("SamplingQuality.Ultra"),
				  3);
	list = obs_properties_add_list(props, SETTING_DEBUG_MODE,
				       obs_module_text("DebugMode"),
				       OBS_COMBO_TYPE_LIST,
				       OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(list,
				  obs_module_text("DebugMode.Off"), 0);
	obs_property_list_add_int(list,
				  obs_module_text("DebugMode.Original"), 1);
	obs_property_list_add_int(list,
				  obs_module_text("DebugMode.Diff"), 2);
	obs_property_list_add_int(list,
				  obs_module_text("DebugMode.Flow"), 3);
	obs_property_list_add_int(list,
				  obs_module_text("DebugMode.Blurred"), 4);
	obs_properties_add_bool(props, SETTING_ONLY_MOVING,
				obs_module_text("OnlyWhenMoving"));
	obs_properties_add_float_slider(props, SETTING_DECAY,
					obs_module_text("Decay"), 0.5,
					0.99, 0.01);
	obs_properties_add_text(props, "flow_note",
				obs_module_text("FlowNote"), OBS_TEXT_INFO);
	return props;
}

// ---- shader passes (all called from filter_video_render) ----

// Build the 3-level gray pyramid from src (levels 1/4, 1/8, 1/16).
static bool build_gray_pyramid(struct motion_blur_filter *f,
			       gs_texture_t *src, gs_texrender_t **gray)
{
	gs_effect_t *fx = f->effect;
	set_tex(f->p_image, src);
	if (!draw_pass(gray[0], f->pyr_w[0], f->pyr_h[0], fx, "Gray", src))
		return false;
	gs_texture_t *g0 = gs_texrender_get_texture(gray[0]);
	set_tex(f->p_image, g0);
	if (!draw_pass(gray[1], f->pyr_w[1], f->pyr_h[1], fx, "Gray", g0))
		return false;
	gs_texture_t *g1 = gs_texrender_get_texture(gray[1]);
	set_tex(f->p_image, g1);
	if (!draw_pass(gray[2], f->pyr_w[2], f->pyr_h[2], fx, "Gray", g1))
		return false;
	return true;
}

// One Lucas-Kanade solve at one pyramid level. i0/i1 are the gray
// textures at that level; init_tex is the coarser level's flow (NULL
// for the coarsest level); out receives (flow.x, flow.y, residual, 0)
// in this level's pixels.
static bool lk_level(struct motion_blur_filter *f, int level,
		     gs_texture_t *i0, gs_texture_t *i1,
		     gs_texture_t *init_tex, bool use_init,
		     gs_texrender_t *out)
{
	uint32_t w = f->pyr_w[level];
	uint32_t h = f->pyr_h[level];
	set_tex(f->p_image, i0);
	set_tex(f->p_image2, i1);
	set_tex(f->p_flow, init_tex);
	set_float(f->p_texel_x, 1.0f / (float)w);
	set_float(f->p_texel_y, 1.0f / (float)h);
	set_float(f->p_use_init, use_init ? 1.0f : 0.0f);
	return draw_pass(out, w, h, f->effect, "LK", i0);
}

// Full flow section: backward LK (current -> previous), forward LK
// (previous -> current), dilation, cut score. Assumes the gray
// pyramids are already built. Returns false on any pass failure.
static bool run_flow(struct motion_blur_filter *f)
{
	gs_texture_t *gc0 = gs_texrender_get_texture(f->gray_cur[0]);
	gs_texture_t *gc1 = gs_texrender_get_texture(f->gray_cur[1]);
	gs_texture_t *gc2 = gs_texrender_get_texture(f->gray_cur[2]);
	gs_texture_t *gp0 = gs_texrender_get_texture(f->gray_prev[0]);
	gs_texture_t *gp1 = gs_texrender_get_texture(f->gray_prev[1]);
	gs_texture_t *gp2 = gs_texrender_get_texture(f->gray_prev[2]);
	if (!gc0 || !gc1 || !gc2 || !gp0 || !gp1 || !gp2)
		return false;

	// Backward flow (current -> previous): coarse to fine.
	if (!lk_level(f, 2, gc2, gp2, NULL, false, f->flow[2]))
		return false;
	gs_texture_t *fl2 = gs_texrender_get_texture(f->flow[2]);
	if (!lk_level(f, 1, gc1, gp1, fl2, true, f->flow[1]))
		return false;
	gs_texture_t *fl1 = gs_texrender_get_texture(f->flow[1]);
	if (!lk_level(f, 0, gc0, gp0, fl1, true, f->flow[0]))
		return false;

	// Forward flow (previous -> current), for consistency checking.
	if (!lk_level(f, 2, gp2, gc2, NULL, false, f->flow[2]))
		return false;
	fl2 = gs_texrender_get_texture(f->flow[2]);
	if (!lk_level(f, 1, gp1, gc1, fl2, true, f->flow[1]))
		return false;
	fl1 = gs_texrender_get_texture(f->flow[1]);
	if (!lk_level(f, 0, gp0, gc0, fl1, true, f->flow_fwd))
		return false;

	// Dilate the backward level-0 flow (max magnitude, 9x9).
	gs_texture_t *fl0 = gs_texrender_get_texture(f->flow[0]);
	uint32_t w0 = f->pyr_w[0];
	uint32_t h0 = f->pyr_h[0];
	set_tex(f->p_image, fl0);
	set_float(f->p_texel_x, 1.0f / (float)w0);
	set_float(f->p_texel_y, 1.0f / (float)h0);
	if (!draw_pass(f->flow_dil, w0, h0, f->effect, "Dilate", fl0))
		return false;

	// Scene-cut score (1x1) from the coarsest gray levels and the
	// forward level-2 residual (flow[2] still holds it).
	set_tex(f->p_image, gc2);
	set_tex(f->p_image2, gp2);
	set_tex(f->p_flow, fl2);
	if (!draw_pass(f->cut_tex, 1, 1, f->effect, "CutScore", gc2))
		return false;
	return true;
}

// Vector-guided blur pass + draw to screen. Returns false on failure.
// On the first frame the history textures are still empty, so they
// are substituted with the current frame (the first_frame uniform
// forces the blur weight to 0 anyway).
static bool run_blur(struct motion_blur_filter *f, gs_texture_t *cur_tex,
		     uint32_t width, uint32_t height)
{
	gs_texture_t *flow_dil = gs_texrender_get_texture(f->flow_dil);
	gs_texture_t *flow_fwd = gs_texrender_get_texture(f->flow_fwd);
	gs_texture_t *cut = gs_texrender_get_texture(f->cut_tex);
	if (!flow_dil || !flow_fwd || !cut)
		return false;
	// v1.0.6 black-screen fix: on the first frame the history
	// textures (previous input / previous output) have NEVER been
	// written. Their texture objects exist (created in
	// filter_create), so a NULL check cannot detect that — and the
	// old code bound the unwritten textures, so the trail sampled
	// black/undefined pixels. Substitute the current frame
	// EXPLICITLY on the first frame, so the trail can only ever
	// sample real frame content. This is the second, independent
	// guard next to the first_frame shader uniform (which forces the
	// blur weight to 0); either guard alone prevents a black first
	// frame, and both together close it even if the installed
	// effect/DLL combination is mismatched.
	gs_texture_t *prev_in =
		f->first_frame
			? cur_tex
			: gs_texrender_get_texture(f->texrender_prev_in);
	gs_texture_t *prev_out =
		f->first_frame
			? cur_tex
			: gs_texrender_get_texture(f->texrender_prev);
	if (!prev_in)
		prev_in = cur_tex;
	if (!prev_out)
		prev_out = cur_tex;

	set_tex(f->p_image, cur_tex);
	set_tex(f->p_image2, prev_in);
	set_tex(f->p_prev_out, prev_out);
	set_tex(f->p_flow, flow_dil);
	set_tex(f->p_flow_fwd, flow_fwd);
	set_tex(f->p_cut_tex, cut);
	set_float(f->p_texel_x, 1.0f / (float)width);
	set_float(f->p_texel_y, 1.0f / (float)height);
	set_float(f->p_blur, (float)f->blur_amount);
	set_float(f->p_shutter, (float)f->shutter_degrees);
	set_float(f->p_threshold, (float)f->motion_threshold);
	set_float(f->p_only_moving, f->only_when_moving ? 1.0f : 0.0f);
	set_float(f->p_debug, (float)f->debug_mode);
	set_float(f->p_taps, (float)quality_to_taps(f->sampling_quality));
	set_float(f->p_first_frame, f->first_frame ? 1.0f : 0.0f);

	if (!draw_pass(f->texrender_out, width, height, f->effect, "Blur",
		       cur_tex))
		return false;

	gs_texture_t *out_tex = gs_texrender_get_texture(f->texrender_out);
	if (!out_tex)
		return false;
	// Single draw (v1.0.6, item 2): this is the ONLY screen draw on
	// the flow path — obs_source_process_filter_end() is deliberately
	// NOT called (see filter_video_render).
	draw_raw_once(out_tex, width, height);
	return true;
}

// Temporal-accumulation fallback (the v1.0.1 blend). Used ONLY when
// the flow pipeline cannot run. Never presented as flow output.
static bool run_fallback(struct motion_blur_filter *f,
			 gs_texture_t *cur_tex, uint32_t width,
			 uint32_t height)
{
	gs_texture_t *prev_tex =
		f->first_frame
			? cur_tex
			: gs_texrender_get_texture(f->texrender_prev);
	if (!prev_tex)
		return false;

	set_tex(f->p_image, cur_tex);
	set_tex(f->p_prev_out, prev_tex);
	set_float(f->p_blur, (float)f->blur_amount);
	set_float(f->p_decay, (float)f->decay);

	if (!draw_pass(f->texrender_out, width, height, f->effect,
		       "Fallback", cur_tex))
		return false;

	gs_texture_t *out_tex = gs_texrender_get_texture(f->texrender_out);
	if (!out_tex)
		return false;
	// Single draw (v1.0.6, item 2): this is the ONLY screen draw on
	// the fallback path — obs_source_process_filter_end() is
	// deliberately NOT called (see filter_video_render).
	draw_raw_once(out_tex, width, height);
	return true;
}

// Read back the PREVIOUS frame's staged cut score (async, one frame
// of latency) and stage this frame's score for the next frame.
// On a cut, queue a history reset for the next frame; the in-shader
// cut factor already suppressed blur on the cut frame itself.
static void handle_cut_readback(struct motion_blur_filter *f)
{
	if (!f->cut_stage)
		return;
	if (f->cut_staged) {
		uint8_t *data = NULL;
		uint32_t linesize = 0;
		if (gs_stagesurface_map(f->cut_stage, &data, &linesize) &&
		    data) {
			float score = (float)data[0] / 255.0f;
			gs_stagesurface_unmap(f->cut_stage);
			if (score > CUT_RESET_THRESHOLD) {
				f->reset_pending = true;
				blog(LOG_INFO,
				     LOG_TAG
				     " scene cut detected (score %.2f), history reset queued for next frame",
				     (double)score);
			}
		}
	}
	gs_texture_t *cut = gs_texrender_get_texture(f->cut_tex);
	if (cut) {
		gs_stage_texture(f->cut_stage, cut);
		f->cut_staged = true;
	}
}

static void filter_video_render(void *data, gs_effect_t *effect)
{
	struct motion_blur_filter *f =
		(struct motion_blur_filter *)data;
	obs_source_t *target = obs_filter_get_target(f->source);
	if (!target)
		return;

	uint32_t width = obs_source_get_width(target);
	uint32_t height = obs_source_get_height(target);
	if (!width || !height)
		return;

	f->frame_counter++;

	// Collect the previous frame's GPU timing samples (async).
	collect_timing(f);

	if (width != f->width || height != f->height) {
		f->width = width;
		f->height = height;
		f->pyr_w[0] = (width + 3) / 4;
		f->pyr_h[0] = (height + 3) / 4;
		f->pyr_w[1] = (width + 7) / 8;
		f->pyr_h[1] = (height + 7) / 8;
		f->pyr_w[2] = (width + 15) / 16;
		f->pyr_h[2] = (height + 15) / 16;
		f->first_frame = true;
		blog(LOG_INFO,
		     LOG_TAG
		     " source size %ux%u, flow pyramid %ux%u / %ux%u / %ux%u",
		     width, height, f->pyr_w[0], f->pyr_h[0], f->pyr_w[1],
		     f->pyr_h[1], f->pyr_w[2], f->pyr_h[2]);
	}
	if (f->reset_pending) {
		f->first_frame = true;
		f->reset_pending = false;
	}

	// Throttled diagnostics: first 5 frames, then every 600th.
	if (f->frame_counter <= 5 ||
	    f->frame_counter % TIMING_LOG_EVERY == 0) {
		blog(LOG_INFO,
		     LOG_TAG
		     " frame %llu %ux%u debug=%d taps=%d flow=%s rendered=%llu skipped=%llu",
		     (unsigned long long)f->frame_counter, width, height,
		     f->debug_mode, quality_to_taps(f->sampling_quality),
		     f->flow_available ? "on" : "fallback",
		     (unsigned long long)f->frames_rendered,
		     (unsigned long long)f->frames_skipped);
		if (f->frame_counter % TIMING_LOG_EVERY == 0)
			log_timing_stats(f);
	}

	// 1. Render the source into texrender_cur.
	// NOTE: obs_source_process_filter_begin has already rendered the
	// target into OBS's internal filter texrender; we capture it a
	// second time into texrender_cur because the flow passes need
	// the input frame as a texture. That is one redundant pass, kept
	// for now — correctness first, optimize later.
	//
	// v1.0.4: a failed texrender_cur begin used to return BEFORE
	// obs_source_process_filter_end, so nothing was drawn at all
	// (black screen). The capture is now tolerant: on failure we
	// continue with cur_tex == NULL and let end() draw the raw
	// frame; the flow/fallback paths are skipped below.
	if (!obs_source_process_filter_begin(f->source, GS_RGBA,
					     OBS_ALLOW_DIRECT_RENDERING)) {
		f->frames_skipped++;
		return;
	}

	gs_texture_t *cur_tex = NULL;
	gs_texrender_reset(f->texrender_cur);
	if (gs_texrender_begin(f->texrender_cur, width, height)) {
		gs_ortho(0.0f, (float)width, 0.0f, (float)height, -100.0f,
			 100.0f);
		obs_source_video_render(target);
		gs_texrender_end(f->texrender_cur);
		cur_tex = gs_texrender_get_texture(f->texrender_cur);
	} else {
		blog(LOG_ERROR,
		     LOG_TAG " texrender_cur begin failed, showing raw frame");
		f->frames_skipped++;
	}

	// 2. Exactly-one-draw rule (v1.0.6, item 2). The filter draws to
	// the screen EXACTLY ONCE per frame. obs_source_process_filter_end
	// draws the raw frame itself (libobs/obs-source.c:
	// render_filter_tex / render_filter_bypass), so calling it AND
	// drawing the processed output double-composites
	// semi-transparent sources (the raw frame is blended once, the
	// processed frame again on top of it). end() is therefore NOT
	// called on any path that draws processed output. Skipping end()
	// leaves no dangling state: begin() already ended its internal
	// texrender, and filter_bypass_active is reset by the next
	// begin(). end() survives only as the last-resort raw draw in
	// step 3, when we hold no frame texture of our own at all.
	//
	// 3. Null-effect passthrough (v1.0.4, kept). When the custom
	// effect failed to load (or the capture above failed) we draw
	// our own captured frame once with the default effect and log
	// once. This path never touches f->effect, so a NULL effect
	// cannot crash or black-screen. Only when we have NO captured
	// frame either do we fall back to end() and let OBS draw the raw
	// frame itself.
	if (!f->effect || !cur_tex) {
		if (!f->effect && !f->effect_unavailable_logged) {
			blog(LOG_WARNING,
			     LOG_TAG " effect unavailable — showing raw frame");
			f->effect_unavailable_logged = true;
		}
		if (cur_tex) {
			draw_raw_once(cur_tex, width, height);
		} else {
			obs_source_process_filter_end(f->source, effect,
						      width, height);
		}
		return;
	}

	bool use_flow = f->flow_available && width >= 64 && height >= 64;
	if (!use_flow && !f->fallback_logged) {
		blog(LOG_WARNING,
		     LOG_TAG
		     " flow pipeline unavailable (available=%d, size %ux%u) — using temporal-accumulation fallback; this is NOT optical flow",
		     f->flow_available ? 1 : 0, width, height);
		f->fallback_logged = true;
	}

	// 4. Flow path or fallback, timed separately. The gray pyramid
	// is built ONLY on the flow path (v1.0.4): in v1.0.3 it was built
	// unconditionally, so a pyramid failure returned before
	// run_fallback() and the fallback was unreachable in that case.
	// On the first flow frame both pyramids come from the current
	// frame, so the flow is ~0 and the blur weight is forced to 0 by
	// the first_frame uniform.
	//
	// v1.0.6: NO early returns after this point. Every failure falls
	// through to the safety net below, which draws the captured raw
	// frame once — a failed render step can never leave the screen
	// empty (the old code returned after end(), which was the only
	// thing keeping the raw frame on screen).
	bool ok = false;
	if (use_flow) {
		bool pyramid_ok = true;
		if (!build_gray_pyramid(f, cur_tex, f->gray_cur)) {
			blog(LOG_ERROR, LOG_TAG " gray pyramid build failed");
			pyramid_ok = false;
		} else if (f->first_frame &&
			   !build_gray_pyramid(f, cur_tex, f->gray_prev)) {
			blog(LOG_ERROR,
			     LOG_TAG
			     " previous-frame gray pyramid build failed");
			pyramid_ok = false;
		}
		if (pyramid_ok) {
			if (f->timer_flow)
				gs_timer_begin(f->timer_flow);
			ok = run_flow(f);
			if (f->timer_flow)
				gs_timer_end(f->timer_flow);
			if (ok) {
				if (f->timer_blur)
					gs_timer_begin(f->timer_blur);
				ok = run_blur(f, cur_tex, width, height);
				if (f->timer_blur)
					gs_timer_end(f->timer_blur);
			}
			if (ok) {
				handle_cut_readback(f);
				// v1.0.6: one-time RUNTIME proof that the
				// flow path actually completed a frame.
				// The init-time "flow pipeline initialized"
				// line cannot prove LK works.
				if (!f->flow_first_logged) {
					blog(LOG_INFO,
					     LOG_TAG
					     " flow first completed a frame (runtime proof the LK pipeline runs; the init-time 'flow pipeline initialized' line alone is not proof)");
					f->flow_first_logged = true;
				}
			}
		}
	} else {
		ok = run_fallback(f, cur_tex, width, height);
	}
	if (!ok) {
		blog(LOG_ERROR,
		     LOG_TAG " render pass failed (%s path), showing raw frame",
		     use_flow ? "flow" : "fallback");
		f->first_frame = true;
		// Safety net: the raw frame stays on screen. end() was
		// deliberately not called above, so this is the single
		// draw for this frame.
		draw_raw_once(cur_tex, width, height);
		return;
	}

	// 5. History swaps. cur / prev_in / prev / out are independent
	// buffers; no pass reads and writes the same one (Stage 0 fix).
	gs_texrender_t *tmp = f->gray_cur[0];
	f->gray_cur[0] = f->gray_prev[0];
	f->gray_prev[0] = tmp;
	tmp = f->gray_cur[1];
	f->gray_cur[1] = f->gray_prev[1];
	f->gray_prev[1] = tmp;
	tmp = f->gray_cur[2];
	f->gray_cur[2] = f->gray_prev[2];
	f->gray_prev[2] = tmp;
	tmp = f->texrender_cur;
	f->texrender_cur = f->texrender_prev_in;
	f->texrender_prev_in = tmp;
	tmp = f->texrender_prev;
	f->texrender_prev = f->texrender_out;
	f->texrender_out = tmp;

	f->first_frame = false;
	f->frames_rendered++;
}

void motion_blur_filter_register(void)
{
	struct obs_source_info info = {};
	info.id = "motion_blur_filter";
	info.type = OBS_SOURCE_TYPE_FILTER;
	info.output_flags = OBS_SOURCE_VIDEO;
	info.get_name = filter_get_name;
	info.create = filter_create;
	info.destroy = filter_destroy;
	info.update = filter_update;
	info.get_defaults = filter_get_defaults;
	info.get_properties = filter_get_properties;
	info.video_render = filter_video_render;

	obs_register_source(&info);
}

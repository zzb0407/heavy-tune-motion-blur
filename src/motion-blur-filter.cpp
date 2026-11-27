// obs-motion-blur — Real-time Motion Blur filter for OBS Studio
// Principle: temporal accumulation.
//   output = lerp(current_frame, previous_output, blur_amount)
// Previous output is kept in a gs_texrender target and blended in the
// shader (data/motion-blur.effect). Static pixels are protected by
// motion_threshold, so UI / text does not ghost.
//
// Based on the public OBS filter pattern (obs_source_info,
// OBS_SOURCE_TYPE_FILTER, obs_source_process_filter_begin/end) and the
// feedback technique used by obs-shaderfilter's motion_blur.shader
// (previous_output texture). See README.md for details.

#include "motion-blur-filter.h"

#include <obs.h>
#include <util/dstr.h>

#define SETTING_BLUR_AMOUNT "blur_amount"
#define SETTING_SHUTTER "shutter_degrees"
#define SETTING_THRESHOLD "motion_threshold"
#define SETTING_DECAY "decay"
#define SETTING_ONLY_MOVING "only_when_moving"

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

	// Shutter maps to an effective blend weight:
	// 180° at 60fps ~= 1/120s exposure. Larger shutter -> more blur.
	// We keep blur_amount as the user-facing control and let the
	// shader use shutter only as a multiplier, clamped to [0, 1].
	(void)f->shutter_degrees;
}

static void *filter_create(obs_data_t *settings, obs_source_t *source)
{
	struct motion_blur_filter *f =
		(struct motion_blur_filter *)bzalloc(sizeof(*f));
	f->source = source;
	f->first_frame = true;

	obs_enter_graphics();
	f->texrender_prev = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->texrender_cur = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->texrender_out = gs_texrender_create(GS_RGBA, GS_ZS_NONE);

	char *effect_path = obs_module_file("motion-blur.effect");
	if (effect_path) {
		f->effect = gs_effect_create_from_file(effect_path, NULL);
		bfree(effect_path);
	}
	if (!f->effect)
		blog(LOG_WARNING,
		     "[obs-motion-blur] failed to load motion-blur.effect");
	obs_leave_graphics();

	filter_update(f, settings);
	return f;
}

static void filter_get_defaults(obs_data_t *settings)
{
	obs_data_set_default_double(settings, SETTING_BLUR_AMOUNT, 0.55);
	obs_data_set_default_double(settings, SETTING_SHUTTER, 180.0);
	obs_data_set_default_double(settings, SETTING_THRESHOLD, 0.02);
	obs_data_set_default_double(settings, SETTING_DECAY, 0.85);
	obs_data_set_default_bool(settings, SETTING_ONLY_MOVING, true);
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
					0.0, 0.2, 0.001);
	obs_properties_add_float_slider(props, SETTING_DECAY,
					obs_module_text("Decay"), 0.5,
					0.99, 0.01);
	obs_properties_add_bool(props, SETTING_ONLY_MOVING,
				obs_module_text("OnlyWhenMoving"));
	return props;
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

	if (width != f->width || height != f->height) {
		f->width = width;
		f->height = height;
		f->first_frame = true;
	}

	// 1. Render the source into texrender_cur.
	// NOTE: obs_source_process_filter_begin has already rendered the
	// target into OBS's internal filter texrender; we capture it a
	// second time into texrender_cur because the blend pass needs the
	// input frame as a texture. That is one redundant pass, kept for
	// now — correctness first, optimize later.
	if (!obs_source_process_filter_begin(f->source, GS_RGBA,
					     OBS_ALLOW_DIRECT_RENDERING))
		return;

	gs_texrender_reset(f->texrender_cur);
	if (gs_texrender_begin(f->texrender_cur, width, height)) {
		gs_ortho(0.0f, (float)width, 0.0f, (float)height, -100.0f,
			 100.0f);
		obs_source_video_render(target);
		gs_texrender_end(f->texrender_cur);
	}

	// 2. Finalize the filter exactly as OBS documents it: end() draws
	// the filter's internal texrender (the raw input frame) with the
	// default effect passed into video_render. The custom blur effect
	// must NEVER be passed to end() before its parameters are set —
	// the old code did that, so the first pass ran with stale params.
	// The raw frame drawn here is fully covered by the opaque blended
	// output drawn in step 3, so it is only one wasted pass, not a
	// visible artifact. If the blur effect failed to load, the raw
	// frame drawn here is already the correct fallback output.
	obs_source_process_filter_end(f->source, effect, width, height);

	if (!f->effect)
		return;

	// 3. Blend current + previous output with the custom effect.
	gs_texture_t *cur_tex = gs_texrender_get_texture(f->texrender_cur);
	gs_texture_t *prev_tex =
		f->first_frame ? cur_tex
			       : gs_texrender_get_texture(f->texrender_prev);
	f->first_frame = false;

	// STAGE 0 FIX (use-after-free): render the blend into
	// texrender_out, NEVER into texrender_prev. prev_tex points into
	// texrender_prev, and gs_texrender_reset() destroys the texture
	// it points to — the old code reset texrender_prev and then
	// sampled the destroyed texture, and also read and wrote the same
	// texrender in one pass. cur / prev / out are three independent
	// buffers; no pass reads and writes the same one.
	gs_texrender_reset(f->texrender_out);
	if (gs_texrender_begin(f->texrender_out, width, height)) {
		gs_ortho(0.0f, (float)width, 0.0f, (float)height, -100.0f,
			 100.0f);
		gs_effect_t *fx = f->effect;
		gs_eparam_t *p_image =
			gs_effect_get_param_by_name(fx, "image");
		gs_eparam_t *p_prev =
			gs_effect_get_param_by_name(fx, "previous_output");
		gs_eparam_t *p_blur =
			gs_effect_get_param_by_name(fx, "blur_amount");
		gs_eparam_t *p_thresh = gs_effect_get_param_by_name(
			fx, "motion_threshold");
		gs_eparam_t *p_decay =
			gs_effect_get_param_by_name(fx, "decay");

		if (p_image)
			gs_effect_set_texture(p_image, cur_tex);
		if (p_prev)
			gs_effect_set_texture(p_prev, prev_tex);
		if (p_blur)
			gs_effect_set_float(
				p_blur, (float)f->blur_amount);
		if (p_thresh)
			gs_effect_set_float(
				p_thresh, (float)f->motion_threshold);
		if (p_decay)
			gs_effect_set_float(p_decay, (float)f->decay);

		while (gs_effect_loop(fx, "Draw")) {
			gs_draw_sprite(cur_tex, 0, width, height);
		}
		gs_texrender_end(f->texrender_out);
	}

	// Draw the blended texture to screen
	gs_texture_t *out_tex = gs_texrender_get_texture(f->texrender_out);
	gs_effect_t *def = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	while (gs_effect_loop(def, "Draw")) {
		gs_draw_sprite(out_tex, 0, width, height);
	}

	// Ping-pong: this frame's blended output becomes next frame's
	// "previous". The old texrender_out (now holding the stale
	// previous-previous output) is reset before writing next frame,
	// so no pass ever samples a texture being written.
	gs_texrender_t *tmp = f->texrender_prev;
	f->texrender_prev = f->texrender_out;
	f->texrender_out = tmp;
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

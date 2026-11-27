#include <obs-module.h>
#include "motion-blur-filter.h"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("heavy-tune-motion-blur", "en-US")

bool obs_module_load(void)
{
	motion_blur_filter_register();
	blog(LOG_INFO, "[heavy-tune-motion-blur] loaded v1.0.2");
	return true;
}

void obs_module_unload(void)
{
	blog(LOG_INFO, "[heavy-tune-motion-blur] unloaded");
}

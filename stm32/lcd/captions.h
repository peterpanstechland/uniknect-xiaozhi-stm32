#pragma once
#include <lvgl.h>

// One foreground subtitle stream is visible on this display.
void captions_clear();
void captions_show(lv_obj_t *label, const char *text, bool append);
void captions_service();

#pragma once

#include <lvgl.h>

#include "src/ui/screensaver/screensaver_config.h"

// The 2.8B screensaver's clock (fork, user 2026-12-12, design "B"): the
// weekday and date in the top left, the hours over the minutes in large thin
// digits (the minutes in amber), at the bottom the value and name of one
// sensor (ScreensaverConfigData::info_entity) on the left and the battery
// level on the right. One full-screen object, not clickable (a tap reaches
// the screensaver overlay); it owns its one-second timer and releases it
// when deleted. Only on DEVICE_WAVESHARE_S3_TOUCH_LCD_2_8B.
namespace stacked_clock {

lv_obj_t* create(lv_obj_t* parent, const ScreensaverConfigData& config);

}  // namespace stacked_clock

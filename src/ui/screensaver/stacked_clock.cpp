#include "src/ui/screensaver/stacked_clock.h"

#if defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_2_8B)

#include <Arduino.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/core/config/config_manager.h"
#include "src/core/i18n/i18n.h"
#include "src/core/power/battery_state.h"
#include "src/fonts/ui_fonts.h"
#include "src/network/bridge/ha_bridge_config.h"
#include "src/tiles/config/grid_layout.h"
#include "src/tiles/runtime/tile_icon_source.h"
#include "src/types/clock/clock_format.h"

LV_FONT_DECLARE(screensaver_digits_200);

namespace stacked_clock {
namespace {

// The design's colors (build/design-mockups: artboard "B").
constexpr uint32_t kWhite = 0xFFFFFF;
constexpr uint32_t kAmber = 0xF0A030;
constexpr uint32_t kSoft = 0xA8ADB4;
constexpr uint32_t kDim = 0x6E737A;

struct Clock {
  lv_obj_t* weekday = nullptr;
  lv_obj_t* date = nullptr;
  lv_obj_t* hours = nullptr;
  lv_obj_t* minutes = nullptr;
  lv_obj_t* value = nullptr;
  lv_obj_t* caption = nullptr;
  lv_obj_t* battery = nullptr;
  lv_timer_t* timer = nullptr;
  uint8_t time_format = clock_tile::TIME_FORMAT_24H;
  String entity;
};

// Design pixels (a 480 px wide screen) in this screen's.
int px(int design) { return design * grid_layout::screen_w() / 480; }

// Rewrites only a changed text: an unchanged one would redraw its area.
void set_text(lv_obj_t* label, const char* text) {
  if (label && strcmp(lv_label_get_text(label), text) != 0) lv_label_set_text(label, text);
}

lv_obj_t* add_label(lv_obj_t* parent, const lv_font_t* font, uint32_t color) {
  lv_obj_t* label = lv_label_create(parent);
  lv_obj_set_style_text_font(label, font, 0);
  lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
  lv_label_set_text(label, "");
  return label;
}

// The weekday in capitals: ASCII, Latin-1 and the Cyrillic of the panel
// fonts (U+0430..U+044F, ё); everything else stays.
void to_upper(const char* in, char* out, size_t size) {
  size_t o = 0;
  for (size_t i = 0; in[i] && o + 2 < size;) {
    const uint8_t a = static_cast<uint8_t>(in[i]);
    const uint8_t b = static_cast<uint8_t>(in[i + 1]);
    if (a < 0x80) {
      out[o++] = (a >= 'a' && a <= 'z') ? static_cast<char>(a - 32) : static_cast<char>(a);
      ++i;
      continue;
    }
    if (!b) break;
    uint8_t x = a, y = b;
    if (a == 0xD0 && b >= 0xB0 && b <= 0xBF) {
      y = b - 0x20;
    } else if (a == 0xD1 && b >= 0x80 && b <= 0x8F) {
      x = 0xD0;
      y = b + 0x20;
    } else if (a == 0xD1 && b == 0x91) {
      x = 0xD0;
      y = 0x81;
    } else if (a == 0xC3 && b >= 0xA0 && b <= 0xBE && b != 0xB7) {
      y = b - 0x20;
    }
    out[o++] = static_cast<char>(x);
    out[o++] = static_cast<char>(y);
    i += 2;
  }
  out[o] = '\0';
}

// The sensor's state for the bottom line: a temperature as whole degrees
// ("-2°"), another number with one decimal and its unit, a text as it is.
// False when nothing is known yet.
bool sensor_text(const String& entity, String& out) {
  String payload;
  if (!tile_icon_source::cached_payload(entity, payload)) return false;
  payload.trim();
  if (!payload.length() || payload == "unknown" || payload == "unavailable") return false;
  String number = payload;
  number.replace(",", ".");
  char* end = nullptr;
  const float value = strtof(number.c_str(), &end);
  if (!end || end == number.c_str() || *end || isnan(value) || isinf(value)) {
    out = payload;
    return true;
  }
  const char* language = configManager.getConfig().language;
  const String unit = haBridgeConfig.findSensorUnit(entity);
  if (unit.indexOf("\xC2\xB0") >= 0) {
    out = i18n::format_number(language, roundf(value), 0) + "\xC2\xB0";
  } else {
    out = i18n::format_number(language, value, 1, true);
    if (unit.length()) out += " " + unit;
  }
  return true;
}

void update(Clock* clock) {
  const char* language = configManager.getConfig().language;
  struct tm now;
  const bool known = getLocalTime(&now, 0);
  if (clock->hours) {
    char text[4] = "--";
    if (known) {
      int hour = now.tm_hour;
      if (clock->time_format == clock_tile::TIME_FORMAT_12H) hour = hour % 12 ? hour % 12 : 12;
      snprintf(text, sizeof(text), "%02d", hour);
    }
    set_text(clock->hours, text);
    if (known) snprintf(text, sizeof(text), "%02d", now.tm_min);
    set_text(clock->minutes, text);
  }
  if (clock->weekday) {
    char weekday[48] = "";
    char date[48] = "";
    if (known) {
      to_upper(clock_tile::weekday_name(now.tm_wday, language), weekday, sizeof(weekday));
      clock_tile::format_date(date, sizeof(date), now.tm_mday, now.tm_mon, now.tm_year + 1900,
                              clock_tile::DATE_FORMAT_D_MONTH, language);
    }
    set_text(clock->weekday, weekday);
    set_text(clock->date, date);
  }
  if (clock->value) {
    String text;
    const bool shown = sensor_text(clock->entity, text);
    set_text(clock->value, shown ? text.c_str() : "");
    String name = shown ? haBridgeConfig.findSensorName(clock->entity) : String();
    set_text(clock->caption, name.c_str());
  }
  if (clock->battery) {
    char text[8] = "";
    if (!batteryStateIsBatteryMissing() && batteryStateHasDisplayPercent()) {
      snprintf(text, sizeof(text), "%d%%", static_cast<int>(batteryStateDisplayPercent()));
    }
    set_text(clock->battery, text);
  }
}

void on_tick(lv_timer_t* timer) {
  update(static_cast<Clock*>(lv_timer_get_user_data(timer)));
}

void on_delete(lv_event_t* e) {
  Clock* clock = static_cast<Clock*>(lv_event_get_user_data(e));
  if (!clock) return;
  if (clock->timer) lv_timer_delete(clock->timer);
  delete clock;
}

}  // namespace

lv_obj_t* create(lv_obj_t* parent, const ScreensaverConfigData& config) {
  const int w = grid_layout::screen_w();
  const int h = grid_layout::screen_h();
  const int margin = px(44);

  lv_obj_t* root = lv_obj_create(parent);
  lv_obj_remove_style_all(root);
  lv_obj_set_size(root, w, h);
  lv_obj_remove_flag(root, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);

  Clock* clock = new Clock();
  const DeviceConfig& device = configManager.getConfig();
  clock->time_format = clock_tile::resolve_time_format(config.time_format, device.global_time_format,
                                                       device.language);
  clock->entity = config.info_entity;

  if (config.show_date || config.show_weekday) {
    clock->weekday = add_label(root, &ui_font_20, kSoft);
    lv_obj_set_style_text_letter_space(clock->weekday, px(2), 0);
    lv_obj_set_pos(clock->weekday, margin, px(56));
    clock->date = add_label(root, &ui_font_20, kDim);
    lv_obj_set_pos(clock->date, margin, px(86));
  }

  if (config.show_time) {
    // The digits' glyphs fill their line (Inter Light, digits only): a
    // label's top is the digits' top. The glyphs start ~12 px right of the
    // pen, so the column starts that much left of the date's.
    const int digits_x = margin - px(12);
    clock->hours = add_label(root, &screensaver_digits_200, kWhite);
    lv_obj_set_style_text_letter_space(clock->hours, -px(6), 0);
    lv_obj_set_pos(clock->hours, digits_x, px(150));
    clock->minutes = add_label(root, &screensaver_digits_200, kAmber);
    lv_obj_set_style_text_letter_space(clock->minutes, -px(6), 0);
    lv_obj_set_pos(clock->minutes, digits_x, px(334));
  }

  const int bottom = h - px(52);
  const int line20 = lv_font_get_line_height(&ui_font_20);
  const int line32 = lv_font_get_line_height(&ui_font_32);
  if (config.info_entity.length()) {
    clock->caption = add_label(root, &ui_font_20, kSoft);
    lv_label_set_long_mode(clock->caption, LV_LABEL_LONG_DOT);
    lv_obj_set_width(clock->caption, w - 2 * margin - px(90));
    lv_obj_set_pos(clock->caption, margin, bottom - line20);
    clock->value = add_label(root, &ui_font_32, kWhite);
    lv_obj_set_pos(clock->value, margin, bottom - line20 - px(4) - line32);
  }
  if (batteryStateSupportsMeasurement()) {
    clock->battery = add_label(root, &ui_font_20, kDim);
    lv_obj_set_width(clock->battery, px(90));
    lv_obj_set_style_text_align(clock->battery, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(clock->battery, w - margin - px(90), bottom - line20);
  }

  update(clock);
  clock->timer = lv_timer_create(on_tick, 1000, clock);
  lv_obj_add_event_cb(root, on_delete, LV_EVENT_DELETE, clock);
  return root;
}

}  // namespace stacked_clock

#endif  // DEVICE_WAVESHARE_S3_TOUCH_LCD_2_8B

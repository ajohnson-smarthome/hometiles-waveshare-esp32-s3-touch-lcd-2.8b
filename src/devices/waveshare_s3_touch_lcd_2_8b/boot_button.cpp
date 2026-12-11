#include "src/devices/device_select.h"

#if defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_2_8B)

#include "src/devices/waveshare_s3_touch_lcd_2_8b/boot_button.h"

#include <Arduino.h>

#include "src/core/config/config_manager.h"
#include "src/core/display/display_manager.h"
#include "src/core/power/power_manager.h"
#include "src/ui/screensaver/image_screensaver.h"
#include "src/ui/ui_manager.h"

namespace boot_button {
namespace {

// Strapping pin with the board's pull-up; the key pulls it to ground.
constexpr uint8_t kPin = 0;
constexpr uint32_t kDebounceMs = 30;

void onPress() {
  if (!configManager.isConfigured()) return;
  if (powerManager.isInSleep()) {
    Serial.println("[BootKey] wake");
    powerManager.wakeFromDisplaySleep("boot key");
    displayManager.resetActivityTimer();
    return;
  }
  displayManager.resetActivityTimer();
  if (is_image_screensaver_visible()) {
    Serial.println("[BootKey] screensaver closed");
    hide_image_screensaver();
    return;
  }
  uiManager.showNextPage();
}

}  // namespace

void service() {
  static bool started = false;
  static bool raw_pressed = false;
  static bool pressed = false;
  static uint32_t changed_ms = 0;
  const uint32_t now = millis();
  if (!started) {
    pinMode(kPin, INPUT_PULLUP);
    // A key still held from boot counts only after its release.
    raw_pressed = pressed = digitalRead(kPin) == LOW;
    changed_ms = now;
    started = true;
    return;
  }
  const bool raw = digitalRead(kPin) == LOW;
  if (raw != raw_pressed) {
    raw_pressed = raw;
    changed_ms = now;
    return;
  }
  if (raw == pressed || now - changed_ms < kDebounceMs) return;
  pressed = raw;
  if (pressed) onPress();
}

}  // namespace boot_button

#endif

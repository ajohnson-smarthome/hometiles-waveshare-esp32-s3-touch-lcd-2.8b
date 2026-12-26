import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

const read = (path) => readFileSync(new URL(`../../../${path}`, import.meta.url), 'utf8');
const dir = 'src/devices/waveshare_s3_touch_lcd_2_8b';
const driver = read(`${dir}/device_waveshare_s3_touch_lcd_2_8b.cpp`);
const header = read(`${dir}/device_waveshare_s3_touch_lcd_2_8b.h`);
const table = read(`${dir}/panel_init.h`);

// Profile: upright 480x640 panel, 4x5 classic grid, flip-only rotation.
assert.match(header, /"waveshare_s3_touch_lcd_2_8b",\s*"Waveshare ESP32-S3-Touch-LCD-2.8B",\s*480,\s*640,\s*4,\s*5,/);
assert.match(header, /RotationStepMode::FlipOnly,\s*0,\s*2,/);

// The stock Arduino SDK has no PSRAM XIP: scan the PSRAM framebuffer
// directly; bounce buffers only with XIP and 64-byte cache lines.
assert.match(driver, /kBounceMode = kHasPsramXip && kHasCacheLine64/);
assert.match(driver, /bounce_buffer_size_px = kRgbBounceBufferPixels/);
assert.match(driver, /kRgbBounceBufferPixels = kBounceMode \? kWidth \* 10 : 0/);
assert.match(driver, /num_fbs = 2/);
assert.match(driver, /kRgbPclkHz = 12000000/);

// Arduino-ESP32's per-VSYNC restart is wired to framebuffer 0: masked right
// after panel_init, armed only once around flash writes and PCLK changes.
assert.match(driver, /esp_lcd_panel_init\(panel_handle_\);\s*if \(err == ESP_OK\) \{[\s\S]*?maskVsyncInterrupt\(\);/);
assert.match(driver, /restart_one_shot_armed_ = true;[\s\S]*esp_lcd_rgb_panel_restart[\s\S]*enableVsyncInterruptOneShot/);

// Flash writes: dark backlight, canonical framebuffer 0, one restart, restore.
const body = (name) => {
  const start = driver.indexOf(`void DeviceWaveshareS3TouchLCD28B::${name}() {`);
  assert.ok(start >= 0, `${name} must exist`);
  return driver.slice(start, driver.indexOf('\n}\n', start));
};
assert.match(body('storageWriteBegin'), /kBounceMode[\s\S]*g_storage_guard_active = true[\s\S]*writeBacklight\(0\)[\s\S]*canonicalizeForStorage/);
assert.match(body('storageWriteEnd'), /restartAfterStorage[\s\S]*g_storage_guard_active = false;\s*writeBacklight\(g_storage_restore_brightness\)/);
assert.match(driver, /if \(g_storage_guard_active\) \{\s*g_storage_restore_brightness = value;\s*return;/,
  'Brightness changes during a flash write wait for its end');

// Board wiring: TCA9554 reset and chip select, Waveshare's ST7701 table.
assert.match(driver, /setExpanderOutput\(kExioLcdCs, false\);\s*ok = ok && g_gfx->begin\(\);\s*setExpanderOutput\(kExioLcdCs, true\);/);
assert.match(table, /WRITE_C8_BYTES, 0xFF, 5, 0x77, 0x01, 0x00, 0x00, 0x13,\s*WRITE_C8_D8, 0xEF, 0x08,/);
assert.equal((table.match(/WRITE_C8_(?:D8|BYTES)/g) || []).length, 49, 'All 49 vendor commands');

// Shared S3 lifecycle hooks include the board.
for (const path of ['HomeTiles.ino', 'src/devices/device.cpp']) {
  assert.match(read(path), /#if defined\(DEVICE_GUITION_ESP32_4848S040\)(?:[^\n]*\\\n)*[^\n]*defined\(DEVICE_WAVESHARE_S3_TOUCH_LCD_2_8B\)/, path);
}
// The battery icon before the time: only on panels that measure a battery,
// in the head bar and in the status card's copy of the head.
const homeBar = read('src/ui/tabs/tiles/home_bar.cpp');
assert.match(homeBar, /int create_battery\(lv_obj_t\* parent, int right, int center_y\) \{\s*if \(!batteryStateSupportsMeasurement\(\)\) return right;/);
assert.match(homeBar, /const int battery_left = create_battery\(bar, marks_right, g\.center_y\);/);
assert.match(homeBar, /void time_tick\(lv_timer_t\*\) \{\s*refresh_time\(false\);\s*refresh_battery\(false\);\s*\}/);
assert.match(read('src/ui/status/status_menu.cpp'), /home_bar::create_battery\(card, marks_right, mid\)/);
// The screensaver's stacked clock (design B): built instead of the shared
// clock widget, full screen and moved only by the pixel shift; its sensor
// is stored, subscribed, declared to the Bridge and picked in the Web Admin.
const screensaver = read('src/ui/screensaver/image_screensaver.cpp');
assert.match(screensaver, /#if defined\(DEVICE_WAVESHARE_S3_TOUCH_LCD_2_8B\)\s*\/\/ The fork's clock[^\n]*\s*st->clock_box = stacked_clock::create\(st->overlay, config\);/);
assert.match(screensaver, /lv_obj_set_pos\(st->clock_box, g_shift\.dx, g_shift\.dy\);\s*return;/);
const stacked = read('src/ui/screensaver/stacked_clock.cpp');
assert.match(stacked, /LV_FONT_DECLARE\(screensaver_digits_200\);/);
assert.match(stacked, /lv_obj_remove_flag\(root, LV_OBJ_FLAG_CLICKABLE\);/, 'A tap reaches the overlay');
assert.match(stacked, /if \(clock->timer\) lv_timer_delete\(clock->timer\);\s*delete clock;/);
assert.match(read('src/fonts/screensaver_digits_200.c'), /#if defined\(DEVICE_WAVESHARE_S3_TOUCH_LCD_2_8B\)[\s\S]*\.get_glyph_bitmap = glyph_cache_bitmap,/);
assert.match(read('src/ui/screensaver/screensaver_config.cpp'), /doc\["info_entity"\] = data_\.info_entity;/);
assert.match(read('src/network/mqtt/mqtt_handlers.cpp'), /add_route\(screensaver\.info_entity, -1, "state"\)/);
assert.match(read('src/network/bridge/entity_search.cpp'), /declaration\.add\("sensors", screensaver_config\.info_entity\.c_str\(\)\)/);
assert.match(read('src/web/server/render/web_admin_html.cpp'), /appendEntityPickerField\(html, "screensaver", "info_entity",/);
assert.match(read('src/web/admin/screensaver/editor.js'), /bind\('screensaver_info_entity', 'change'/);
// Battery saver: levels from the screensaver and display sleep, the panel
// awake before the backlight returns, Wi-Fi following the saver, the
// scanout waits sized for the clock that runs, and the Web Admin switch.
const power = read('src/core/power/power_manager.cpp');
assert.match(power, /if \(screensaverConfig\.get\(\)\.power_saving && !isSleepBlocked\(\)\) \{\s*if \(is_display_sleeping\) \{\s*level = 2;\s*\} else if \(is_image_screensaver_visible\(\)\) \{\s*level = 1;/);
assert.match(power, /DeviceWaveshareS3TouchLCD28B::displaySetPowerLevel\(level\);/);
assert.match(power, /BoardHAL::setBrightness\(0\);\s*#if defined\(DEVICE_WAVESHARE_S3_TOUCH_LCD_2_8B\)[^#]*applyBatterySaverLevel\(0\);/, 'Panel wakes before the backlight');
assert.match(power, /void PowerManager::update\(uint32_t last_activity_time\) \{\s*serviceNight\(last_activity_time\);\s*#if defined\(DEVICE_WAVESHARE_S3_TOUCH_LCD_2_8B\)\s*serviceBatterySaver\(\);/);
assert.match(read('src/network/network_manager.cpp'), /const bool saving = powerManager\.batterySaverActive\(\);[\s\S]*WiFi\.setSleep\(saving \? WIFI_PS_MIN_MODEM : WIFI_PS_NONE\);/);
assert.doesNotMatch(driver, /kRgbFramePeriodMs \* \d/, 'Frame waits follow the running clock');
assert.match(driver, /if \(previous == 2\) \{\s*\/\/[^\n]*\s*sendPanelCommand\(0x11\);\s*delay\(120\);\s*sendPanelCommand\(0x29\);/);
assert.match(driver, /if \(level == 2\) \{\s*\/\/[^\n]*\s*sendPanelCommand\(0x28\);\s*sendPanelCommand\(0x10\);/);
assert.match(driver, /setPixelClock\(levelPixelClockHz\(g_power_level\), "Update-check end,"\);/);
assert.match(read('src/ui/screensaver/screensaver_config.cpp'), /loaded\.power_saving = doc\["power_saving"\] \| true;[\s\S]*doc\["power_saving"\] = data_\.power_saving;/);
assert.match(read('src/web/admin/screensaver/editor.js'), /bind\('screensaverPowerSaving', 'change'/);
assert.match(read('src/web/server/render/web_admin_html.cpp'), /id="screensaverPowerSaving"/);
console.log('PASS: 2.8B driver follows the Guition S3 RGB pipeline');

// Waveshare ESP32-S3-Touch-LCD-2.8B driver. The RGB pipeline is the Guition
// ESP32-4848S040 driver's (src/devices/guition_esp32_4848s040, through its GS-T3E
// derivative): Arduino_GFX's RGB display on a direct PSRAM double framebuffer,
// the S3's per-VSYNC DMA restart masked, atomic full-frame commits, and a
// backlight blackout with one canonical restart around flash writes. Board
// specifics: 480x640, Waveshare's ST7701S table, a TCA9554 expander for the
// panel and touch reset and the panel chip select, GT911 on the shared I2C bus.
#include "src/devices/device_select.h"

#if defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_2_8B)

#include "src/devices/waveshare_s3_touch_lcd_2_8b/device_waveshare_s3_touch_lcd_2_8b.h"
#include "src/devices/waveshare_s3_touch_lcd_2_8b/panel_init.h"

#include <Arduino.h>
#include <Arduino_GFX_Library.h>

#include <LittleFS.h>
#include <WiFi.h>
#include <Wire.h>
#include <esp_err.h>
#include <esp_heap_caps.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_rgb.h>
#include <esp_phy_init.h>
#include <esp_private/periph_ctrl.h>
#include <hal/lcd_ll.h>

#include <algorithm>
#include <cstring>
#include <iterator>

namespace {

using DeviceWaveshareS3TouchLCD28B::kProfile;
constexpr const char* kLogName = "Waveshare 2.8B";
constexpr int16_t kWidth = kProfile.screen_width;
constexpr int16_t kHeight = kProfile.screen_height;

// Shared control I2C bus: TCA9554 expander and GT911 (Waveshare I2C_Driver.h).
constexpr int8_t kI2cSda = 15;
constexpr int8_t kI2cScl = 7;
constexpr uint32_t kI2cFrequency = 400000;

// TCA9554 at 0x20 (Waveshare TCA9554PWR.h). EXIO1..EXIO8 are bits 0..7.
constexpr uint8_t kExpanderAddress = 0x20;
constexpr uint8_t kExpanderOutputRegister = 0x01;
constexpr uint8_t kExpanderConfigRegister = 0x03;
constexpr uint8_t kExioLcdReset = 1u << 0;    // EXIO1
constexpr uint8_t kExioTouchReset = 1u << 1;  // EXIO2
constexpr uint8_t kExioLcdCs = 1u << 2;       // EXIO3
constexpr uint8_t kExioSdD3 = 1u << 3;        // EXIO4, card deselected high
constexpr uint8_t kExioBuzzer = 1u << 7;      // EXIO8, active high
constexpr uint8_t kExioOutputs =
    kExioLcdReset | kExioTouchReset | kExioLcdCs | kExioSdD3 | kExioBuzzer;

// ST7701 3-wire command bus (Waveshare Display_ST7701.h): the init table,
// then only sleep in/out for the battery saver; the chip select is on the
// expander.
constexpr int8_t kPanelSck = 2;
constexpr int8_t kPanelMosi = 1;

// RGB565 bus, esp_lcd data lines D0..D15 (Waveshare Display_ST7701.h).
constexpr int8_t kRgbDe = 40;
constexpr int8_t kRgbVsync = 39;
constexpr int8_t kRgbHsync = 38;
constexpr int8_t kRgbPclk = 41;
constexpr int kRgbDataPins[16] = {5, 45, 48, 47, 21, 14, 13, 12,
                                  11, 10, 9, 46, 3, 8, 18, 17};

// Waveshare porches. The vendor runs 30 MHz from SRAM bounce buffers; here
// the panel scans the PSRAM framebuffer directly, so the clock keeps the
// Guition release's PSRAM load (12 MHz, 24 MB/s).
constexpr uint32_t kHsyncPulse = 10, kHsyncBack = 70, kHsyncFront = 60;
constexpr uint32_t kVsyncPulse = 10, kVsyncBack = 20, kVsyncFront = 20;
constexpr uint32_t kRgbPclkHz = 12000000;
// Espressif recommends lowering PCLK while RGB scanout competes with network
// traffic; the Guition update-check guard uses the same 6 MHz.
constexpr uint32_t kUpdateCheckRgbPclkHz = 6000000;
constexpr uint32_t kRgbHorizontalTotal =
    kWidth + kHsyncPulse + kHsyncBack + kHsyncFront;
constexpr uint32_t kRgbVerticalTotal =
    kHeight + kVsyncPulse + kVsyncBack + kVsyncFront;
constexpr uint32_t rgbFramePeriodMs(uint32_t pclk_hz) {
  return ((kRgbHorizontalTotal * kRgbVerticalTotal * 1000U) + pclk_hz - 1U) /
         pclk_hz;
}
constexpr uint32_t kRgbFramePeriodMs = rgbFramePeriodMs(kRgbPclkHz);
// Battery saver (fork, power_manager.cpp): the scanout reads the whole PSRAM
// framebuffer every frame, so a slower clock is less PSRAM and LCD traffic.
// The screensaver runs at ~19 Hz; in display sleep the ST7701 is asleep and
// ignores the stream. Sleep keeps the update check's proven 6 MHz: each
// clock change waits a few frames, and slower frames would delay the wake.
constexpr uint32_t kSaverRgbPclkHz = 8000000;
constexpr uint32_t kSleepRgbPclkHz = 6000000;

#if (defined(CONFIG_SPIRAM_XIP_FROM_PSRAM) && CONFIG_SPIRAM_XIP_FROM_PSRAM) || \
    ((defined(CONFIG_SPIRAM_FETCH_INSTRUCTIONS) && CONFIG_SPIRAM_FETCH_INSTRUCTIONS) && \
     (defined(CONFIG_SPIRAM_RODATA) && CONFIG_SPIRAM_RODATA))
constexpr bool kHasPsramXip = true;
#else
constexpr bool kHasPsramXip = false;
#endif
#if defined(CONFIG_ESP32S3_DATA_CACHE_LINE_64B) && \
    CONFIG_ESP32S3_DATA_CACHE_LINE_64B
constexpr bool kHasCacheLine64 = true;
#else
constexpr bool kHasCacheLine64 = false;
#endif
// The cache-fed bounce path cannot refill while the stock Arduino SDK
// disables the external-memory cache for a main-flash write (Espressif RGB LCD
// documentation). Only an SDK with PSRAM XIP and 64-byte lines gets bounce
// buffers; the stock SDK scans the PSRAM framebuffer directly.
constexpr bool kBounceMode = kHasPsramXip && kHasCacheLine64;
constexpr size_t kRgbBounceBufferPixels = kBounceMode ? kWidth * 10 : 0;

constexpr int8_t kBacklightPin = 6;
// Waveshare drives the backlight at 20 kHz (inaudible).
constexpr uint32_t kBacklightFrequency = 20000;
constexpr uint8_t kBacklightResolution = 10;
static_assert(40000000u / (kBacklightFrequency << kBacklightResolution) >= 1u &&
                  40000000u / (kBacklightFrequency << kBacklightResolution) < 1024u,
              "Backlight PWM rate is outside the S3 LEDC divider range");
constexpr uint16_t kBacklightMaxDuty = (1u << kBacklightResolution) - 1u;
constexpr uint32_t kBacklightDutyLatchMs =
    (1000u + kBacklightFrequency - 1u) / kBacklightFrequency + 1u;

constexpr int8_t kTouchInt = 16;
constexpr uint8_t kTouchAddressPrimary = 0x5D;
constexpr uint8_t kTouchAddressAlternate = 0x14;
constexpr uint16_t kTouchProductIdRegister = 0x8140;
constexpr uint16_t kTouchStatusRegister = 0x814E;
constexpr uint16_t kTouchPointRegister = 0x814F;
// Keep a held point across GT911 "no new frame" polls, but release after 16
// consecutive real errors (about 128 ms at the 8 ms input period).
constexpr uint8_t kTouchErrorReleaseThreshold = 16;

class WaveshareAtomicRgbDisplay final : public Arduino_RGB_Display {
 public:
  WaveshareAtomicRgbDisplay(uint8_t rotation, Arduino_DataBus* bus)
      : Arduino_RGB_Display(kWidth, kHeight, nullptr, rotation, true, bus,
                            GFX_NOT_DEFINED, kWaveshare28bInitOperations,
                            sizeof(kWaveshare28bInitOperations)) {}

  // The caller has reset the panel and holds its chip select low.
  bool begin(int32_t speed = GFX_NOT_DEFINED) override {
    if (speed != GFX_SKIP_DATABUS_BEGIN && _bus && !_bus->begin()) {
      return false;
    }
    if (_bus && _init_operations_len > 0) {
      _bus->batchOperation(const_cast<uint8_t*>(_init_operations),
                           _init_operations_len);
    }

    esp_lcd_rgb_panel_config_t config{};
    config.clk_src = LCD_CLK_SRC_DEFAULT;
    config.timings.pclk_hz = kRgbPclkHz;
    config.timings.h_res = kWidth;
    config.timings.v_res = kHeight;
    config.timings.hsync_pulse_width = kHsyncPulse;
    config.timings.hsync_back_porch = kHsyncBack;
    config.timings.hsync_front_porch = kHsyncFront;
    config.timings.vsync_pulse_width = kVsyncPulse;
    config.timings.vsync_back_porch = kVsyncBack;
    config.timings.vsync_front_porch = kVsyncFront;
    config.timings.flags.pclk_active_neg = 0;  // Waveshare: rising edge
    config.data_width = 16;
    // IDF 6 names the 16-bit frame buffer by its color format (was
    // bits_per_pixel = 16).
    config.in_color_format = LCD_COLOR_FMT_RGB565;
    config.out_color_format = LCD_COLOR_FMT_RGB565;
    config.num_fbs = 2;
    config.bounce_buffer_size_px = kRgbBounceBufferPixels;
    config.dma_burst_size = 64;  // was psram_trans_align, its alias in IDF 5.5
    config.hsync_gpio_num = static_cast<gpio_num_t>(kRgbHsync);
    config.vsync_gpio_num = static_cast<gpio_num_t>(kRgbVsync);
    config.de_gpio_num = static_cast<gpio_num_t>(kRgbDe);
    config.pclk_gpio_num = static_cast<gpio_num_t>(kRgbPclk);
    config.disp_gpio_num = GPIO_NUM_NC;
    // IDF 6 types the RGB pins as gpio_num_t.
    std::transform(std::begin(kRgbDataPins), std::end(kRgbDataPins),
                   config.data_gpio_nums,
                   [](int pin) { return static_cast<gpio_num_t>(pin); });
    config.flags.fb_in_psram = true;
    config.flags.double_fb = true;

    esp_err_t err = esp_lcd_new_rgb_panel(&config, &panel_handle_);
    if (err == ESP_OK) {
      esp_lcd_rgb_panel_event_callbacks_t callbacks{};
      callbacks.on_vsync = onVsync;
      callbacks.on_frame_buf_complete = onFrameComplete;
      err = esp_lcd_rgb_panel_register_event_callbacks(panel_handle_,
                                                       &callbacks, this);
    }
    if (err == ESP_OK) err = esp_lcd_panel_reset(panel_handle_);
    if (err == ESP_OK) err = esp_lcd_panel_init(panel_handle_);
    if (err == ESP_OK) {
      // panel_init() starts the stream and enables VSYNC. Arduino-ESP32 3.3.7
      // sets CONFIG_LCD_RGB_RESTART_IN_VSYNC, and IDF 5.5.2 wires the S3
      // restart link to framebuffer 0: that per-frame restart defeats double
      // buffering and shifts the picture when it runs late. Mask it at once;
      // the continuous RGB/GDMA stream does not depend on it.
      maskVsyncInterrupt();
    }
    if (err == ESP_OK) {
      err = esp_lcd_rgb_panel_get_frame_buffer(
          panel_handle_, 2, reinterpret_cast<void**>(&framebuffers_[0]),
          reinterpret_cast<void**>(&framebuffers_[1]));
    }
    if (err != ESP_OK || !framebuffers_[0] || !framebuffers_[1]) {
      Serial.printf("[Display/S3] Double framebuffer init failed: %s (0x%X)\n",
                    esp_err_to_name(err), static_cast<unsigned>(err));
      return false;
    }

    active_index_ = 0;
    pending_index_ = 0;
    atomic_pending_ = false;
    canonical_fb0_valid_ = true;
    _framebuffer = framebuffers_[0];
    return true;
  }

  bool beginAtomicFrame(const char* reason) {
    if (!panel_handle_ || !framebuffers_[0] || !framebuffers_[1]) return false;
    if (storage_transition_) return false;
    if (atomic_pending_) return true;
    pending_index_ = active_index_ ^ 1U;
    if (pending_index_ == 0) canonical_fb0_valid_ = false;
    _framebuffer = framebuffers_[pending_index_];
    atomic_pending_ = true;
    atomic_started_ms_ = millis();
    (void)reason;
    return true;
  }

  bool commitAtomicFrame() {
    if (!atomic_pending_ || !panel_handle_) return false;
    flush(true);
    if (pending_index_ == 0) canonical_fb0_valid_ = true;
    const uint32_t eof_start = frame_complete_count_;
    const esp_err_t err = esp_lcd_panel_draw_bitmap(
        panel_handle_, 0, 0, _fb_width, _fb_height,
        framebuffers_[pending_index_]);
    // Three EOFs cover the current frame, the one old frame that DMA prefetch
    // may still emit, and the completed new frame.
    const bool presented =
        err == ESP_OK &&
        waitForFrameCompletions(eof_start, 3, frame_period_ms_ * 5U + 20U);
    if (err == ESP_OK) {
      active_index_ = pending_index_;
      canonical_fb0_valid_ = active_index_ == 0;
    }
    _framebuffer = framebuffers_[active_index_];
    atomic_pending_ = false;
    atomic_started_ms_ = 0;
    return err == ESP_OK && presented;
  }

  void service() {
    // A software JPEG decode can take seconds before LVGL's first full-screen
    // flush; only a truly abandoned transition is dropped.
    if (!atomic_pending_ || atomic_started_ms_ == 0 ||
        millis() - atomic_started_ms_ < 15000U) {
      return;
    }
    _framebuffer = framebuffers_[active_index_];
    atomic_pending_ = false;
    atomic_started_ms_ = 0;
    Serial.printf("[Display/S3] Atomic redraw timeout, keeping framebuffer %u\n",
                  static_cast<unsigned>(active_index_));
  }

  // The S3 restart descriptor always starts at framebuffer 0: make it hold the
  // shown frame and scan it before the flash cache goes away.
  bool canonicalizeForStorage() {
    if (!panel_handle_) return false;
    storage_transition_ = true;
    if (atomic_pending_) commitAtomicFrame();
    if (active_index_ == 0) {
      _framebuffer = framebuffers_[0];
      canonical_fb0_valid_ = true;
      return true;
    }
    memcpy(framebuffers_[0], framebuffers_[active_index_], _framebuffer_size);
    // The CPU copy lands in cached PSRAM; write it back before GDMA scans it.
    Cache_WriteBack_Addr(reinterpret_cast<uint32_t>(framebuffers_[0]),
                         _framebuffer_size);
    canonical_fb0_valid_ = true;
    const uint32_t eof_start = frame_complete_count_;
    const esp_err_t err = esp_lcd_panel_draw_bitmap(
        panel_handle_, 0, 0, _fb_width, _fb_height, framebuffers_[0]);
    if (err == ESP_OK) {
      waitForFrameCompletions(eof_start, 3, frame_period_ms_ * 5U + 20U);
      active_index_ = 0;
    }
    _framebuffer = framebuffers_[active_index_];
    return canonical_fb0_valid_;
  }

  // One IDF restart at a real VSYNC, then two whole frames.
  esp_err_t restartAfterStorage(uint32_t& wait_ms) {
    wait_ms = 0;
    if (!panel_handle_ || !canonical_fb0_valid_) {
      storage_transition_ = false;
      return ESP_ERR_INVALID_STATE;
    }
    restart_vsync_seen_ = false;
    restart_one_shot_armed_ = true;
    const uint32_t started_ms = millis();
    esp_err_t err = esp_lcd_rgb_panel_restart(panel_handle_);
    if (err == ESP_OK) {
      enableVsyncInterruptOneShot();
      while (!restart_vsync_seen_ &&
             millis() - started_ms < frame_period_ms_ * 3U + 20U) {
        delay(1);
      }
      if (!restart_vsync_seen_) {
        err = ESP_ERR_TIMEOUT;
      } else if (!waitForFrameCompletions(restart_eof_baseline_, 2,
                                          frame_period_ms_ * 4U + 20U)) {
        err = ESP_ERR_TIMEOUT;
      }
    }
    maskVsyncInterrupt();
    restart_one_shot_armed_ = false;
    if (restart_vsync_seen_) {
      // The VSYNC ISR restarted through framebuffer 0 after our callback.
      active_index_ = 0;
      _framebuffer = framebuffers_[0];
    }
    wait_ms = millis() - started_ms;
    storage_transition_ = false;
    return err;
  }

  esp_err_t setPixelClockAndResynchronize(uint32_t pclk_hz, uint32_t& wait_ms) {
    wait_ms = 0;
    if (!canonicalizeForStorage()) {
      storage_transition_ = false;
      return ESP_ERR_INVALID_STATE;
    }
    const esp_err_t result = esp_lcd_rgb_panel_set_pclk(panel_handle_, pclk_hz);
    if (result != ESP_OK) {
      storage_transition_ = false;
      return result;
    }
    // Until the restart the old or the new clock may run: wait for the slower.
    frame_period_ms_ = std::max(rgbFramePeriodMs(pclk_hz_), rgbFramePeriodMs(pclk_hz));
    pclk_hz_ = pclk_hz;
    // The one-shot VSYNC lets IDF apply the new clock at a frame boundary.
    const esp_err_t restarted = restartAfterStorage(wait_ms);
    frame_period_ms_ = rgbFramePeriodMs(pclk_hz);
    return restarted;
  }

  uint32_t pixelClockHz() const { return pclk_hz_; }

 private:
  static bool IRAM_ATTR onFrameComplete(esp_lcd_panel_handle_t,
                                        const esp_lcd_rgb_panel_event_data_t*,
                                        void* user_ctx) {
    auto* self = static_cast<WaveshareAtomicRgbDisplay*>(user_ctx);
    if (self) ++self->frame_complete_count_;
    return false;
  }

  static bool IRAM_ATTR onVsync(esp_lcd_panel_handle_t,
                                const esp_lcd_rgb_panel_event_data_t*,
                                void* user_ctx) {
    auto* self = static_cast<WaveshareAtomicRgbDisplay*>(user_ctx);
    if (!self || !self->restart_one_shot_armed_) return false;
    // IDF calls this before its restart routine: masking here leaves exactly
    // one restart, the one of the current ISR.
    PERIPH_RCC_ATOMIC() {
      lcd_ll_enable_interrupt(&LCD_CAM, LCD_LL_EVENT_RGB, false);
    }
    self->restart_one_shot_armed_ = false;
    self->restart_eof_baseline_ = self->frame_complete_count_;
    self->restart_vsync_seen_ = true;
    return false;
  }

  static void maskVsyncInterrupt() {
    PERIPH_RCC_ATOMIC() {
      lcd_ll_enable_interrupt(&LCD_CAM, LCD_LL_EVENT_RGB, false);
      lcd_ll_clear_interrupt_status(&LCD_CAM, LCD_LL_EVENT_RGB);
    }
  }

  static void enableVsyncInterruptOneShot() {
    PERIPH_RCC_ATOMIC() {
      // A masked VSYNC stays latched; clear it or the ISR restarts mid-frame.
      lcd_ll_clear_interrupt_status(&LCD_CAM, LCD_LL_EVENT_RGB);
      lcd_ll_enable_interrupt(&LCD_CAM, LCD_LL_EVENT_RGB, true);
    }
  }

  bool waitForFrameCompletions(uint32_t start, uint32_t count,
                               uint32_t timeout_ms) const {
    const uint32_t started_ms = millis();
    while (static_cast<uint32_t>(frame_complete_count_ - start) < count &&
           millis() - started_ms < timeout_ms) {
      delay(1);
    }
    return static_cast<uint32_t>(frame_complete_count_ - start) >= count;
  }

  esp_lcd_panel_handle_t panel_handle_ = nullptr;
  uint16_t* framebuffers_[2] = {nullptr, nullptr};
  uint8_t active_index_ = 0;
  uint8_t pending_index_ = 0;
  bool atomic_pending_ = false;
  bool storage_transition_ = false;
  bool canonical_fb0_valid_ = true;
  uint32_t atomic_started_ms_ = 0;
  volatile uint32_t frame_complete_count_ = 0;
  volatile bool restart_one_shot_armed_ = false;
  volatile bool restart_vsync_seen_ = false;
  volatile uint32_t restart_eof_baseline_ = 0;
  // The scanout clock now running and its frame time (battery saver).
  uint32_t pclk_hz_ = kRgbPclkHz;
  uint32_t frame_period_ms_ = kRgbFramePeriodMs;
};

Arduino_DataBus* g_panel_bus = nullptr;
WaveshareAtomicRgbDisplay* g_gfx = nullptr;

bool g_display_ready = false;
bool g_backlight_ready = false;
bool g_touch_ready = false;
bool g_littlefs_ready = false;
uint8_t g_expander_latch = kExioLcdReset | kExioTouchReset | kExioLcdCs | kExioSdD3;
uint8_t g_brightness = 160;  // until the settings are read
uint8_t g_applied_brightness = 0;
uint8_t g_rotation = kProfile.rotation_default;
uint8_t g_touch_address = 0;
uint16_t g_storage_write_depth = 0;
bool g_storage_guard_active = false;
uint8_t g_storage_restore_brightness = 0;
bool g_update_check_display_guard_active = false;
// Battery saver level (displaySetPowerLevel): 0 normal, 1 screensaver,
// 2 display sleep with the ST7701 asleep.
uint8_t g_power_level = 0;
bool g_touch_active = false;
int16_t g_touch_last_x = 0;
int16_t g_touch_last_y = 0;
uint8_t g_touch_status_error_streak = 0;
uint8_t g_touch_point_error_streak = 0;

bool writeExpander(uint8_t reg, uint8_t value) {
  Wire.beginTransmission(kExpanderAddress);
  Wire.write(reg);
  Wire.write(value);
  return Wire.endTransmission() == 0;
}

bool setExpanderOutput(uint8_t mask, bool high) {
  const uint8_t value = high ? (g_expander_latch | mask) : (g_expander_latch & ~mask);
  if (!writeExpander(kExpanderOutputRegister, value)) return false;
  g_expander_latch = value;
  return true;
}

bool initExpander() {
  // Program the idle levels before the pins become outputs; the other lines
  // stay inputs.
  if (!writeExpander(kExpanderOutputRegister, g_expander_latch) ||
      !writeExpander(kExpanderConfigRegister, static_cast<uint8_t>(~kExioOutputs))) {
    Serial.printf("[Device/%s] TCA9554 not found at 0x%02X\n", kLogName,
                  kExpanderAddress);
    return false;
  }
  return true;
}

void ensureStorageLayout() {
  if (!g_littlefs_ready) return;
  LittleFS.mkdir("/_tile_grids");
  LittleFS.mkdir("/_tile_links");
}

bool writeTouchRegister(uint16_t reg, uint8_t value) {
  if (!g_touch_address) return false;
  Wire.beginTransmission(g_touch_address);
  Wire.write(static_cast<uint8_t>(reg >> 8));
  Wire.write(static_cast<uint8_t>(reg & 0xFF));
  Wire.write(value);
  return Wire.endTransmission() == 0;
}

bool readTouchRegisters(uint16_t reg, uint8_t* data, size_t len) {
  if (!g_touch_address || !data || len == 0 || len > 32) return false;
  Wire.beginTransmission(g_touch_address);
  Wire.write(static_cast<uint8_t>(reg >> 8));
  Wire.write(static_cast<uint8_t>(reg & 0xFF));
  if (Wire.endTransmission(false) != 0) return false;
  const size_t received =
      Wire.requestFrom(static_cast<int>(g_touch_address), static_cast<int>(len));
  if (received != len) {
    while (Wire.available()) Wire.read();
    return false;
  }
  for (size_t i = 0; i < len; ++i) data[i] = static_cast<uint8_t>(Wire.read());
  return true;
}

bool probeTouchAddress(uint8_t address) {
  Wire.beginTransmission(address);
  if (Wire.endTransmission() != 0) return false;
  g_touch_address = address;
  uint8_t product_id[4] = {};
  if (!readTouchRegisters(kTouchProductIdRegister, product_id,
                          sizeof(product_id))) {
    g_touch_address = 0;
    return false;
  }
  Serial.printf("[Device/%s] GT911 at 0x%02X, id=%c%c%c%c\n", kLogName, address,
                product_id[0], product_id[1], product_id[2], product_id[3]);
  return true;
}

bool probeTouch() {
  return probeTouchAddress(kTouchAddressPrimary) ||
         probeTouchAddress(kTouchAddressAlternate);
}

bool initTouch() {
  if (g_touch_ready) return true;
  // Waveshare GT911_Touch_Reset(): INT low across the reset edge selects
  // address 0x5D; INT stays low for 200 ms, is driven high, then released.
  pinMode(kTouchInt, OUTPUT);
  digitalWrite(kTouchInt, LOW);
  setExpanderOutput(kExioTouchReset, false);
  delay(10);
  setExpanderOutput(kExioTouchReset, true);
  delay(200);
  digitalWrite(kTouchInt, HIGH);
  pinMode(kTouchInt, INPUT);

  bool found = false;
  for (int attempt = 0; attempt < 5 && !found; ++attempt) {
    if (attempt) delay(50);
    found = probeTouch();
  }
  if (!found) {
    Serial.printf("[Device/%s] GT911 not found at 0x5D/0x14\n", kLogName);
    return false;
  }
  writeTouchRegister(kTouchStatusRegister, 0);
  g_touch_active = false;
  g_touch_ready = true;
  return true;
}

bool initBacklight() {
  if (g_backlight_ready) return true;
  pinMode(kBacklightPin, OUTPUT);
  digitalWrite(kBacklightPin, LOW);
  if (!ledcAttach(kBacklightPin, kBacklightFrequency, kBacklightResolution)) {
    Serial.printf("[Device/%s] Backlight PWM init failed\n", kLogName);
    return false;
  }
  g_backlight_ready = true;
  ledcWrite(kBacklightPin, 0);
  return true;
}

void writeBacklight(uint8_t value) {
  if (!g_backlight_ready && !initBacklight()) return;
  ledcWrite(kBacklightPin,
            (static_cast<uint32_t>(value) * kBacklightMaxDuty + 127u) / 255u);
  g_applied_brightness = value;
}

// While a flash write keeps the backlight dark, a brightness change (Home
// Assistant, sleep, wake) only replaces the level restored afterwards.
void applyBrightness(uint8_t value, bool remember = true) {
  if (remember) g_brightness = value;
  if (g_storage_guard_active) {
    g_storage_restore_brightness = value;
    return;
  }
  writeBacklight(value);
}

// The scanout clock the battery saver level asks for.
uint32_t levelPixelClockHz(uint8_t level) {
  return level >= 2 ? kSleepRgbPclkHz : level == 1 ? kSaverRgbPclkHz : kRgbPclkHz;
}

void setPixelClock(uint32_t pclk_hz, const char* why) {
  if (!g_display_ready || !g_gfx || g_gfx->pixelClockHz() == pclk_hz) return;
  uint32_t wait_ms = 0;
  const esp_err_t result = g_gfx->setPixelClockAndResynchronize(pclk_hz, wait_ms);
  Serial.printf("[Display/S3] %s PCLK %u kHz: %s in %lu ms\n", why,
                static_cast<unsigned>(pclk_hz / 1000U), esp_err_to_name(result),
                static_cast<unsigned long>(wait_ms));
}

// One ST7701 command on the 3-wire bus that loaded the init table; the
// chip select is on the expander. Sleep in/out work while the RGB stream runs.
bool sendPanelCommand(uint8_t command) {
  if (!g_panel_bus || !setExpanderOutput(kExioLcdCs, false)) return false;
  g_panel_bus->beginWrite();
  g_panel_bus->writeCommand(command);
  g_panel_bus->endWrite();
  return setExpanderOutput(kExioLcdCs, true);
}

bool initDisplay() {
  if (g_display_ready) return true;

  g_panel_bus = new Arduino_SWSPI(GFX_NOT_DEFINED, GFX_NOT_DEFINED, kPanelSck,
                                  kPanelMosi, GFX_NOT_DEFINED);
  g_gfx = new WaveshareAtomicRgbDisplay(g_rotation, g_panel_bus);
  if (!g_panel_bus || !g_gfx) return false;

  // Hardware reset and chip select through the expander (Waveshare
  // ST7701_Reset / ST7701_CS_EN), then the vendor table and the RGB stream.
  bool ok = setExpanderOutput(kExioLcdReset, false);
  delay(10);
  ok = ok && setExpanderOutput(kExioLcdReset, true);
  delay(120);
  ok = ok && setExpanderOutput(kExioLcdCs, false);
  ok = ok && g_gfx->begin();
  setExpanderOutput(kExioLcdCs, true);
  if (!ok) {
    Serial.printf("[Device/%s] ST7701 RGB display init failed\n", kLogName);
    return false;
  }

  g_gfx->fillScreen(0x0000);
  g_display_ready = true;
  Serial.printf(
      "[Device/%s] Display ready, %dx%d, %s, PCLK=%u MHz, frame=%u ms, "
      "VSYNC-restart=storage-only, PSRAM free=%u KB\n",
      kLogName, kWidth, kHeight,
      kBounceMode ? "xip-bounce10" : "direct-psram-flash-guard",
      static_cast<unsigned>(kRgbPclkHz / 1000000),
      static_cast<unsigned>(kRgbFramePeriodMs),
      static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
  return true;
}

void mapTouch(uint16_t raw_x, uint16_t raw_y, int16_t& x, int16_t& y) {
  x = static_cast<int16_t>(raw_x);
  y = static_cast<int16_t>(raw_y);
  if ((g_rotation & 0x03) == 2) {
    x = kWidth - 1 - x;
    y = kHeight - 1 - y;
  }
}

}  // namespace

bool DeviceWaveshareS3TouchLCD28B::init() {
  Serial.printf("[Device/%s] Initialising board...\n", kLogName);
  if (!psramFound()) {
    Serial.printf("[Device/%s] ERROR: octal PSRAM not detected\n", kLogName);
    return false;
  }
  Serial.printf("[Device/%s] Flash=%u MB, PSRAM=%u MB\n", kLogName,
                static_cast<unsigned>(ESP.getFlashChipSize() / (1024 * 1024)),
                static_cast<unsigned>(ESP.getPsramSize() / (1024 * 1024)));

  if (!initBacklight()) return false;
  applyBrightness(0, false);

  // Mount (or format) LittleFS before the RGB stream starts scanning PSRAM.
  if (!initLittleFS()) return false;

  // The first WiFi start after an erased NVS calibrates RF and commits ~2 KB
  // of PHY data; do that flash write before RGB/GDMA starts.
  auto* phy_calibration = static_cast<esp_phy_calibration_data_t*>(
      heap_caps_malloc(sizeof(esp_phy_calibration_data_t),
                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (phy_calibration &&
      esp_phy_load_cal_data_from_nvs(phy_calibration) != ESP_OK) {
    WiFi.persistent(false);
    if (WiFi.mode(WIFI_STA)) WiFi.mode(WIFI_OFF);
  }
  if (phy_calibration) heap_caps_free(phy_calibration);

  if (!Wire.begin(kI2cSda, kI2cScl, kI2cFrequency) || !initExpander()) return false;
  if (!initDisplay()) return false;
  if (!initTouch()) {
    Serial.printf("[Device/%s] Touch unavailable; continuing\n", kLogName);
  }
  return true;
}

void DeviceWaveshareS3TouchLCD28B::update() {
  if (g_gfx) g_gfx->service();
  // A GT911 missed at boot is probed again (without another reset) and the
  // touch state is logged once the USB console can be attached.
  static uint32_t last_report_ms = 0;
  const uint32_t now = millis();
  if (now - last_report_ms >= 30000U) {
    last_report_ms = now;
    if (!g_touch_ready && probeTouch()) {
      writeTouchRegister(kTouchStatusRegister, 0);
      g_touch_ready = true;
    }
    if (!g_touch_ready || now < 120000U) {
      Serial.printf("[Device/%s] touch ready=%u addr=0x%02X\n", kLogName,
                    g_touch_ready ? 1U : 0U, g_touch_address);
    }
  }
}

void DeviceWaveshareS3TouchLCD28B::displayPushPixels(int32_t x, int32_t y,
                                                     int32_t w, int32_t h,
                                                     const uint16_t* data) {
  if (!g_display_ready || !g_gfx || !data || w <= 0 || h <= 0) return;
  g_gfx->draw16bitRGBBitmap(static_cast<int16_t>(x), static_cast<int16_t>(y),
                            const_cast<uint16_t*>(data), static_cast<int16_t>(w),
                            static_cast<int16_t>(h));
}

void DeviceWaveshareS3TouchLCD28B::displayPushPixelsDMA(int32_t x, int32_t y,
                                                        int32_t w, int32_t h,
                                                        const uint16_t* data) {
  displayPushPixels(x, y, w, h, data);
}

bool DeviceWaveshareS3TouchLCD28B::displayTryFullFramePreview(
    int32_t, int32_t, int32_t, int32_t, int32_t, const uint16_t*, size_t, bool) {
  return false;
}

bool DeviceWaveshareS3TouchLCD28B::displayBeginAtomicFrame(const char* reason) {
  return g_display_ready && g_gfx && g_gfx->beginAtomicFrame(reason);
}

void DeviceWaveshareS3TouchLCD28B::displayUpdateCheckGuardBegin() {
  if (g_update_check_display_guard_active || !g_display_ready || !g_gfx) return;
  g_update_check_display_guard_active = true;
  // A battery saver clock below the guard's stays.
  if (g_gfx->pixelClockHz() <= kUpdateCheckRgbPclkHz) return;
  setPixelClock(kUpdateCheckRgbPclkHz, "Update-check");
}

void DeviceWaveshareS3TouchLCD28B::displayUpdateCheckGuardEnd() {
  if (!g_update_check_display_guard_active) return;
  g_update_check_display_guard_active = false;
  // Back to the clock of the battery saver level.
  setPixelClock(levelPixelClockHz(g_power_level), "Update-check end,");
}

void DeviceWaveshareS3TouchLCD28B::displaySetPowerLevel(uint8_t level) {
  level = std::min<uint8_t>(level, 2);
  if (level == g_power_level || !g_display_ready || !g_gfx) return;
  const uint8_t previous = g_power_level;
  g_power_level = level;
  if (previous == 2) {
    // ST7701 sleep out needs 120 ms before the next command (datasheet).
    sendPanelCommand(0x11);
    delay(120);
    sendPanelCommand(0x29);
  }
  // During the update check its own slower clock stays until its end.
  const uint32_t pclk_hz = levelPixelClockHz(level);
  if (!g_update_check_display_guard_active ||
      pclk_hz < g_gfx->pixelClockHz()) {
    setPixelClock(pclk_hz, "Battery saver");
  }
  if (level == 2) {
    // Display off, then sleep in: the panel's own driving stops.
    sendPanelCommand(0x28);
    sendPanelCommand(0x10);
    delay(5);
  }
}

void DeviceWaveshareS3TouchLCD28B::displayWaitDMA() {}

void DeviceWaveshareS3TouchLCD28B::displayFillScreen(uint16_t color) {
  if (g_display_ready && g_gfx) g_gfx->fillScreen(color);
}

void DeviceWaveshareS3TouchLCD28B::displaySetRotation(uint8_t rotation) {
  g_rotation = rotation & 0x03;
  if (g_display_ready && g_gfx) g_gfx->setRotation(g_rotation);
}

void DeviceWaveshareS3TouchLCD28B::setBrightness(uint8_t value) {
  applyBrightness(value);
}

uint8_t DeviceWaveshareS3TouchLCD28B::getBrightness() { return g_brightness; }

bool DeviceWaveshareS3TouchLCD28B::getTouch(int16_t& x, int16_t& y) {
  if (!g_touch_ready) return false;

  const auto return_held_point = [&]() {
    if (!g_touch_active) return false;
    x = g_touch_last_x;
    y = g_touch_last_y;
    return true;
  };
  const auto return_held_or_fail_safe = [&](uint8_t& error_streak) {
    if (error_streak < UINT8_MAX) ++error_streak;
    if (!g_touch_active || error_streak < kTouchErrorReleaseThreshold) {
      return return_held_point();
    }
    g_touch_active = false;
    g_touch_status_error_streak = 0;
    g_touch_point_error_streak = 0;
    return false;
  };

  uint8_t status = 0;
  if (!readTouchRegisters(kTouchStatusRegister, &status, 1)) {
    return return_held_or_fail_safe(g_touch_status_error_streak);
  }
  g_touch_status_error_streak = 0;
  // Bit 7 means "new coordinate frame ready", not "finger down": keep the
  // point until GT911 publishes a ready frame with zero points.
  if ((status & 0x80) == 0) return return_held_point();

  const uint8_t points = status & 0x0F;
  if (points == 0) {
    writeTouchRegister(kTouchStatusRegister, 0);
    g_touch_active = false;
    g_touch_point_error_streak = 0;
    return false;
  }
  if (points > 5) {
    writeTouchRegister(kTouchStatusRegister, 0);
    return return_held_or_fail_safe(g_touch_point_error_streak);
  }

  uint8_t point[8] = {};
  const bool read_ok = readTouchRegisters(kTouchPointRegister, point, sizeof(point));
  writeTouchRegister(kTouchStatusRegister, 0);
  if (!read_ok) return return_held_or_fail_safe(g_touch_point_error_streak);

  const uint16_t raw_x = static_cast<uint16_t>(point[1] | (point[2] << 8));
  const uint16_t raw_y = static_cast<uint16_t>(point[3] | (point[4] << 8));
  if (raw_x >= kWidth || raw_y >= kHeight) {
    return return_held_or_fail_safe(g_touch_point_error_streak);
  }

  g_touch_point_error_streak = 0;
  mapTouch(raw_x, raw_y, x, y);
  g_touch_last_x = x;
  g_touch_last_y = y;
  g_touch_active = true;
  return true;
}

void DeviceWaveshareS3TouchLCD28B::displaySleep() { applyBrightness(0, false); }

// Dark when the brightness is 0: waking from sleep shows nothing until the
// new picture is there (PowerManager::wakeFromDisplaySleep).
void DeviceWaveshareS3TouchLCD28B::displayWake() {
  applyBrightness(g_brightness, false);
}

void DeviceWaveshareS3TouchLCD28B::displayWakeDark() { applyBrightness(0, false); }

void DeviceWaveshareS3TouchLCD28B::displayPowerSaveOn() { displaySleep(); }

void DeviceWaveshareS3TouchLCD28B::displayPowerSaveOff() { displayWake(); }

void DeviceWaveshareS3TouchLCD28B::displayWaitDisplay() {
  if (g_display_ready && g_gfx) g_gfx->commitAtomicFrame();
}

void DeviceWaveshareS3TouchLCD28B::prepareForRestart() {
  applyBrightness(0, false);
  if (g_display_ready && g_gfx) {
    g_gfx->fillScreen(0x0000);
    g_gfx->flush(true);
  }
  delay(20);
}

// The board's microSD slot is not supported by this profile.
bool DeviceWaveshareS3TouchLCD28B::initSDCard() { return false; }

bool DeviceWaveshareS3TouchLCD28B::storageReady() { return g_littlefs_ready; }

fs::FS& DeviceWaveshareS3TouchLCD28B::storageFS() { return LittleFS; }

void DeviceWaveshareS3TouchLCD28B::storageWriteBegin() {
  if (g_storage_write_depth < UINT16_MAX) ++g_storage_write_depth;
  if (g_storage_write_depth != 1) return;
  // Bounce mode is flash-safe with PSRAM XIP; the stock SDK is not.
  if (kBounceMode || !g_display_ready || !g_gfx) return;

  g_storage_restore_brightness = g_applied_brightness;
  g_storage_guard_active = true;
  if (g_applied_brightness != 0) {
    writeBacklight(0);
    delay(kBacklightDutyLatchMs);
  }
  if (!g_gfx->canonicalizeForStorage()) {
    Serial.println("[Display/S3] Failed to canonicalize framebuffer before flash write");
  }
}

void DeviceWaveshareS3TouchLCD28B::storageWriteEnd() {
  if (g_storage_write_depth == 0) return;
  if (--g_storage_write_depth != 0) return;
  if (!g_storage_guard_active) return;

  uint32_t wait_ms = 0;
  const esp_err_t result = g_gfx->restartAfterStorage(wait_ms);
  if (result != ESP_OK) {
    Serial.printf("[Display/S3] RGB restart after flash write failed: %s (0x%X)\n",
                  esp_err_to_name(result), static_cast<unsigned>(result));
  }
  g_storage_guard_active = false;
  writeBacklight(g_storage_restore_brightness);
}

bool DeviceWaveshareS3TouchLCD28B::sdReady() { return false; }

fs::FS& DeviceWaveshareS3TouchLCD28B::sdFS() { return LittleFS; }

bool DeviceWaveshareS3TouchLCD28B::suspendSDCardForNetworkTransition() {
  return false;
}

bool DeviceWaveshareS3TouchLCD28B::resumeSDCardAfterNetworkTransition() {
  return false;
}

bool DeviceWaveshareS3TouchLCD28B::initLittleFS() {
  if (g_littlefs_ready) return true;
  if (!LittleFS.begin(true, "/littlefs", 10, "spiffs")) {
    Serial.printf("[Device/%s] LittleFS mount failed\n", kLogName);
    return false;
  }
  g_littlefs_ready = true;
  ensureStorageLayout();
  Serial.printf("[Device/%s] LittleFS ready, total=%u, used=%u\n", kLogName,
                static_cast<unsigned>(LittleFS.totalBytes()),
                static_cast<unsigned>(LittleFS.usedBytes()));
  return true;
}

void DeviceWaveshareS3TouchLCD28B::migrateStorageFromSD() {
  if (!initLittleFS() || LittleFS.exists("/_migrated")) return;
  storageWriteBegin();
  ensureStorageLayout();
  File flag = LittleFS.open("/_migrated", FILE_WRITE);
  if (flag) {
    flag.print("1");
    flag.close();
  }
  storageWriteEnd();
}

#endif  // defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_2_8B)

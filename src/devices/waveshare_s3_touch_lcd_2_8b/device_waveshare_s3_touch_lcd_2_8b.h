#pragma once

#include <FS.h>
#include <stddef.h>
#include <stdint.h>

#include "src/devices/device_types.h"

// Waveshare ESP32-S3-Touch-LCD-2.8B: ESP32-S3R8 (16 MB flash, 8 MB octal
// PSRAM), 480x640 ST7701S RGB panel, GT911 touch, TCA9554 I/O expander for the
// panel/touch reset and chip selects. The display pipeline is the Guition
// ESP32-4848S040 driver's (direct PSRAM double framebuffer, VSYNC restart
// masked, flash-write blackout); README.md lists the board facts and sources.
namespace DeviceWaveshareS3TouchLCD28B {

inline constexpr Device::Profile kProfile{
    "waveshare_s3_touch_lcd_2_8b",
    "Waveshare ESP32-S3-Touch-LCD-2.8B",
    480,
    640,
    4,
    5,
    10,
    3,
    111,
    118,
    4,
    1,
    // The panel is upright by itself; the UI only flips it.
    Device::RotationStepMode::FlipOnly,
    0,
    2,
    // Battery: voltage on GPIO4 only (src/core/power/battery_state.cpp).
    Device::Capabilities{true, false, false, false, false, false},
    Device::kNoHardwareIoProfile,
};

bool init();
void update();

void displayPushPixels(int32_t x, int32_t y, int32_t w, int32_t h,
                       const uint16_t* data);
void displayPushPixelsDMA(int32_t x, int32_t y, int32_t w, int32_t h,
                          const uint16_t* data);
bool displayTryFullFramePreview(int32_t x, int32_t y, int32_t w, int32_t h,
                                int32_t source_stride,
                                const uint16_t* data, size_t data_size,
                                bool byte_swap);
// Prepare the inactive RGB framebuffer for one tear-free full-screen redraw.
// Normal partial UI updates continue to use the active framebuffer directly.
bool displayBeginAtomicFrame(const char* reason);
// Temporarily reduce RGB scanout bandwidth around the HTTPS version check.
void displayUpdateCheckGuardBegin();
void displayUpdateCheckGuardEnd();
// Battery saver (fork, power_manager.cpp): 0 normal, 1 screensaver (slower
// RGB scanout), 2 display sleep (ST7701 asleep, slowest scanout). The caller
// keeps the backlight dark around level 2.
void displaySetPowerLevel(uint8_t level);
void displayWaitDMA();
void displayFillScreen(uint16_t color);
void displaySetRotation(uint8_t rotation);

void setBrightness(uint8_t value);
uint8_t getBrightness();

bool getTouch(int16_t& x, int16_t& y);

void displaySleep();
void displayWake();
void displayWakeDark();
void displayPowerSaveOn();
void displayPowerSaveOff();
void displayWaitDisplay();
void prepareForRestart();

bool initSDCard();
bool storageReady();
fs::FS& storageFS();
void storageWriteBegin();
void storageWriteEnd();

bool sdReady();
fs::FS& sdFS();
bool suspendSDCardForNetworkTransition();
bool resumeSDCardAfterNetworkTransition();

bool initLittleFS();
void migrateStorageFromSD();

}  // namespace DeviceWaveshareS3TouchLCD28B

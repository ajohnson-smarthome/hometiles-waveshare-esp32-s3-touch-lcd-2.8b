#include "src/core/power/battery_state.h"

#if defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_2_8B)

#include <soc/soc_caps.h>

// secure_random.cpp borrows the SAR ADC as entropy source on chips without a
// radio; there nothing else may read the ADC. The ESP32-S3 has a radio and
// reads its RNG directly, so the ADC is free.
#if !SOC_WIFI_SUPPORTED && !SOC_BT_SUPPORTED
#error "Battery ADC reads conflict with the radio-less entropy source"
#endif

// Waveshare ESP32-S3-Touch-LCD-2.8B: the cell (BAT, after the ETA6098 charger)
// feeds a 200k/100k divider; BAT_ADC goes through R24 (0R) to GPIO4 (ADC1).
// The charger's STAT pin only drives the green LED and there is no VBUS sense,
// so charging and mains power are unknown: the level comes from the voltage
// alone and reads high while the cell charges.
namespace {

constexpr uint8_t kAdcPin = 4;
constexpr float kDividerRatio = 3.0f;
// Calibration factor from the Waveshare demo (BAT_Driver.h).
constexpr float kCalibration = 0.992857f;
constexpr uint32_t kSampleIntervalMs = 2000;
constexpr int kSamplesPerRead = 16;
// Below this the divider sees no cell (switched off or not connected).
constexpr int32_t kMissingMv = 2500;
// Exponential filter on the voltage, then 1 % hysteresis on the level.
constexpr float kFilterAlpha = 0.15f;

struct CurvePoint {
  int16_t mv;
  int8_t pct;
};

// Single-cell LiPo under light load, highest first.
constexpr CurvePoint kCurve[] = {
    {4180, 100}, {4100, 92}, {4030, 85}, {3970, 77}, {3920, 70},
    {3870, 62},  {3830, 54}, {3800, 46}, {3780, 38}, {3760, 31},
    {3740, 24},  {3710, 17}, {3680, 11}, {3640, 6},  {3580, 3},
    {3450, 0},
};

BatteryTelemetry g_state = {
    .on_mains = false,
    .battery_missing = true,
    .level_valid = false,
    .level_pct = -1,
    .raw_level_pct = -1,
    .voltage_mv = 0,
    .current_ma = 0,
    .vbus_mv = -1,
    .has_vbus = false,
    .charging = false,
};

bool g_adc_ready = false;
uint32_t g_last_sample_ms = 0;
float g_filtered_mv = -1.0f;
uint32_t g_last_log_ms = 0;

int32_t readCellMillivolts() {
  uint32_t sum = 0;
  for (int i = 0; i < kSamplesPerRead; ++i) {
    sum += analogReadMilliVolts(kAdcPin);
  }
  const float pin_mv = static_cast<float>(sum) / kSamplesPerRead;
  return static_cast<int32_t>(pin_mv * kDividerRatio / kCalibration + 0.5f);
}

int32_t percentFromMillivolts(int32_t mv) {
  constexpr size_t n = sizeof(kCurve) / sizeof(kCurve[0]);
  if (mv >= kCurve[0].mv) return 100;
  if (mv <= kCurve[n - 1].mv) return 0;
  for (size_t i = 1; i < n; ++i) {
    if (mv >= kCurve[i].mv) {
      const CurvePoint& hi = kCurve[i - 1];
      const CurvePoint& lo = kCurve[i];
      const float t = static_cast<float>(mv - lo.mv) / (hi.mv - lo.mv);
      return static_cast<int32_t>(lo.pct + t * (hi.pct - lo.pct) + 0.5f);
    }
  }
  return 0;
}

void sample(uint32_t now) {
  if (!g_adc_ready) {
    analogReadResolution(12);
    analogSetPinAttenuation(kAdcPin, ADC_11db);
    g_adc_ready = true;
  }
  const int32_t mv = readCellMillivolts();

  if (mv < kMissingMv) {
    g_filtered_mv = -1.0f;
    g_state.battery_missing = true;
    g_state.level_valid = false;
    g_state.level_pct = -1;
    g_state.raw_level_pct = -1;
    g_state.voltage_mv = mv;
  } else {
    if (g_filtered_mv < 0.0f) {
      g_filtered_mv = static_cast<float>(mv);
    } else {
      g_filtered_mv += kFilterAlpha * (static_cast<float>(mv) - g_filtered_mv);
    }
    const int32_t filtered = static_cast<int32_t>(g_filtered_mv + 0.5f);
    const int32_t pct = percentFromMillivolts(filtered);
    g_state.battery_missing = false;
    g_state.voltage_mv = filtered;
    g_state.raw_level_pct = percentFromMillivolts(mv);
    if (!g_state.level_valid || pct > g_state.level_pct + 1 ||
        pct < g_state.level_pct - 1 || pct == 0 || pct == 100) {
      g_state.level_pct = pct;
    }
    g_state.level_valid = true;
  }

  if (g_last_log_ms == 0 || now - g_last_log_ms >= 60000UL) {
    g_last_log_ms = now;
    Serial.printf("[Battery] %ld mV (raw %ld mV), %ld %%%s\n",
                  static_cast<long>(g_state.voltage_mv), static_cast<long>(mv),
                  static_cast<long>(g_state.level_pct),
                  g_state.battery_missing ? ", no cell" : "");
  }
}

}  // namespace

bool batteryStateSupportsMeasurement() { return true; }

void batteryStateUpdate() {
  const uint32_t now = millis();
  if (g_adc_ready && now - g_last_sample_ms < kSampleIntervalMs) return;
  g_last_sample_ms = now;
  sample(now);
}

const BatteryTelemetry& batteryStateGet() { return g_state; }

bool batteryStateIsOnMains() { return false; }

bool batteryStateIsBatteryMissing() {
  batteryStateUpdate();
  return g_state.battery_missing;
}

bool batteryStateHasDisplayPercent() { return g_state.level_valid; }

int32_t batteryStateDisplayPercent() {
  return g_state.level_valid ? g_state.level_pct : -1;
}

int32_t batteryStateRawPercent() { return g_state.raw_level_pct; }

#else  // no battery measurement on this profile

// The shared telemetry implementation returns "on mains, no battery" defaults
// for every profile without device-specific battery telemetry.

static BatteryTelemetry g_stub = {
  .on_mains = true,
  .battery_missing = true,
  .level_valid = false,
  .level_pct = -1,
  .raw_level_pct = -1,
  .voltage_mv = 0,
  .current_ma = 0,
  .vbus_mv = 5000,
  .has_vbus = true,
  .charging = false,
};

bool batteryStateSupportsMeasurement() { return false; }

void batteryStateUpdate() {
  // nothing to poll
}

const BatteryTelemetry& batteryStateGet() {
  return g_stub;
}

bool batteryStateIsOnMains() {
  return true;
}

bool batteryStateIsBatteryMissing() {
  return true;
}

bool batteryStateHasDisplayPercent() {
  return false;
}

int32_t batteryStateDisplayPercent() {
  return -1;
}

int32_t batteryStateRawPercent() {
  return -1;
}

#endif

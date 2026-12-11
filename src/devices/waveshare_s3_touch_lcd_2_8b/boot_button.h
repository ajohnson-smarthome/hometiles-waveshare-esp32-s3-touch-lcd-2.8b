#pragma once

// The BOOT key of the Waveshare ESP32-S3-Touch-LCD-2.8B (GPIO0, active low)
// turns the pages: a press shows the next page, after the last one Home. A
// sleeping display or the screensaver only wakes. Called every loop pass,
// awake and asleep.
namespace boot_button {
void service();
}

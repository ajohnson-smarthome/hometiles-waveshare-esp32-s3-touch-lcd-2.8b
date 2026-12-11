# HomeTiles for the Waveshare ESP32-S3-Touch-LCD-2.8B

A fork of [HomeTiles](https://github.com/GalusPeres/HomeTiles) by GalusPeres, the Home Assistant touch panel firmware, with support for the **Waveshare ESP32-S3-Touch-LCD-2.8B**: a 2.8-inch 480×640 board with a Li-ion battery header.

Upstream HomeTiles does not ship this board. This fork adds the board, follows every upstream release (our commits are rebased onto each upstream tag), and publishes ready-to-flash binaries for this board only.

For everything about HomeTiles itself (tiles, the Web Admin, the Home Assistant Bridge integration), see the [upstream README](https://github.com/GalusPeres/HomeTiles#readme) and [documentation](https://github.com/GalusPeres/HomeTiles).

## Hardware

| Part | Details |
|---|---|
| SoC | ESP32-S3R8, 16 MB flash, 8 MB PSRAM |
| Display | ST7701S, 480×640 RGB, 9-bit SPI init |
| Touch | GT911 (0x5D, fallback 0x14) |
| IO expander | TCA9554 (0x20): panel reset, touch reset, panel CS |
| Battery | MX1.25 header, 1-cell Li-ion; voltage on GPIO4 through a 200k/100k divider |
| Keys | BOOT (GPIO0) turns pages; RESET is a hardware reset |

Not supported: microSD (settings live in LittleFS on flash), speaker, microphone, camera, IMU.

## What this fork adds

- **Board driver.** Double frame buffer in PSRAM, following upstream's Guition 4848S040 and GS-T3E S3 RGB drivers. The RGB scan restarts on VSYNC only after flash writes and clock changes, so saving settings does not shift the picture.
- **Battery level.** The board has no fuel gauge and no charge-status or USB-detect signal (the charger's STAT pin only drives the LED). The level is estimated from the cell voltage, so it reads high while charging. It is reported as the panel's battery sensor through the HomeTiles Bridge and in `/api/status` (`battery_mv`, `battery_pct`, `battery_missing`).
- **Panel info sensors.** Local sensors for battery voltage, Wi-Fi signal and uptime, available to tiles on the panel.
- **BOOT key turns pages.** A press shows the next page, then Home after the last one. It also wakes a sleeping display, closes the screensaver, and returns Home from settings, a popup or a folder.
- **Updates from this fork.** The panel's built-in update check and its icon file download use this repository's releases. Fork versions carry a fourth part: `v0.9.10.1` is the first fork build on upstream `v0.9.10`.

## Install

Download the files from the [latest release](https://github.com/ajohnson-smarthome/hometiles-waveshare-esp32-s3-touch-lcd-2.8b/releases/latest):

- `hometiles_<version>_waveshare_s3_touch_lcd_2_8b_factory.bin` is the full image for a first install. **It erases the whole flash, including settings.**
- `hometiles_<version>_waveshare_s3_touch_lcd_2_8b.bin` updates a panel that already runs HomeTiles and keeps its settings.

**First install over USB:**

```sh
esptool --chip esp32s3 --port /dev/cu.usbmodemXXXX write-flash 0x0 hometiles_<version>_waveshare_s3_touch_lcd_2_8b_factory.bin
```

If the board does not enter download mode, hold **BOOT**, press **RESET**, then release **BOOT**. After the first boot, the panel opens a `Waveshare_S3_28B_Config` Wi-Fi access point for setup.

**Updates:** use the panel's own update check, or upload the update `.bin` in the Web Admin's firmware update.

To go back to the stock Waveshare demo: [waveshareteam/ESP32-S3-Touch-LCD-2.8B](https://github.com/waveshareteam/ESP32-S3-Touch-LCD-2.8B/tree/main/firmware).

## Build

GitHub Actions builds every push. Pushing a `vX.Y.Z.N` tag that matches `FW_VERSION` in `version.txt` publishes a release ([workflow](https://github.com/ajohnson-smarthome/hometiles-waveshare-esp32-s3-touch-lcd-2.8b/blob/main/.github/workflows/waveshare-2.8b.yml)).

To build locally, follow upstream's toolchain: arduino-cli, Arduino-ESP32 3.3.7 and the pinned libraries from the `waveshare_s3_touch_lcd_2_8b` profile in `sketch.yaml`. Then compile with the flags from the workflow's *Compile firmware* step.

## Keeping up with upstream

```sh
git fetch upstream --tags
git rebase vX.Y.Z          # the new upstream tag
node tools/run-tests.mjs
# set FW_VERSION to vX.Y.Z.1, commit, tag, push main (force) and the tag
```

Upstream's own `firmware.yml` and `docs.yml` workflows are disabled in this fork's Actions settings.

## License and credits

MIT, the same as upstream. HomeTiles by [GalusPeres](https://github.com/GalusPeres). The panel init sequence and battery calibration come from Waveshare's examples for this board.

#pragma once

#include "src/devices/hardware_io_profile.h"

namespace DeviceGuitionESP324848S040 {

// The relay build drives its three relays with GPIO 40, 2 and 1, HIGH switches
// them on (issue #204; vendor schematic and a measured board in
// chipguyhere/ESP32-S3-4848S040_board, ESPHome's config for the same board).
// The one-relay build has the first of them. The speaker build has no relays
// and uses the same three pins for its amplifier; HomeTiles plays no sound on
// this board, and all three stay behind the relay variant.
inline constexpr Device::HardwareIoPinOption kHardwareIoPins[] = {
    {40, Device::kHardwareIoPinSwitch | Device::kHardwareIoPinOnboard,
     "Relay 1 (relay variant, GPIO 40)", "guition_4848s040_relay",
     Device::HardwareIoOutputLogic::ActiveHigh},
    {2, Device::kHardwareIoPinSwitch | Device::kHardwareIoPinOnboard,
     "Relay 2 (relay variant, GPIO 2)", "guition_4848s040_relay",
     Device::HardwareIoOutputLogic::ActiveHigh},
    {1, Device::kHardwareIoPinSwitch | Device::kHardwareIoPinOnboard,
     "Relay 3 (relay variant, GPIO 1)", "guition_4848s040_relay",
     Device::HardwareIoOutputLogic::ActiveHigh},
};

inline constexpr Device::HardwareIoProfile kHardwareIoProfile =
    Device::makeHardwareIoProfile(kHardwareIoPins);

}  // namespace DeviceGuitionESP324848S040

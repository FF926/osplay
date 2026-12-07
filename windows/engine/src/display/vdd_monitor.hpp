#pragma once

#include "virtual_display_provider.hpp"

#include <cstdint>
#include <string>
#include <vector>

struct DISPLAYCONFIG_PATH_INFO;

namespace osplay::engine {

/// Which of the driver's devices to look at.
enum class VddScope : std::uint8_t {
    /// The devices Osplay created. Another program's devices with the same driver may show a
    /// monitor of their own, which is never Osplay's to use.
    Osplay,
    /// Osplay's active targets with an independent source that can be changed safely.
    OsplayIndependent,
    /// Independent targets on another application's MttVDD devices.
    ForeignIndependent,
    /// Every program's devices: the viewer offers none of their displays.
    Any,
};

struct VddTarget {
    std::wstring instance;
    std::uint32_t target_id;
    std::wstring gdi_name;
};

[[nodiscard]] bool same_vdd_target(const VddTarget& left, const VddTarget& right);
[[nodiscard]] bool matches_vdd_target(const DISPLAYCONFIG_PATH_INFO& path, const VddTarget& target);

/// Device instance and connector identify the target even if its GDI source name changes.
[[nodiscard]] win::Expected<std::vector<VddTarget>, DisplayError> vdd_targets(VddScope scope);

/// GDI names (\\.\DISPLAYn) of the Virtual Display Driver's active monitors, through the CCD
/// API: device by device in instance ID order, and by target (the driver's connector index) within
/// a device. MonitorNotFound while none has joined the desktop yet; VddNotInstalled while the
/// scope holds no device at all.
[[nodiscard]] win::Expected<std::vector<std::wstring>, DisplayError>
vdd_gdi_device_names(VddScope scope);

} // namespace osplay::engine

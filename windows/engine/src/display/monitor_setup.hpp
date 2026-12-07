#pragma once

#include "vdd_monitor.hpp"
#include "virtual_display_provider.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <vector>

namespace osplay::engine {

/// Newly prepared monitor targets, or why none could be given.
using MonitorSetup = win::Expected<std::vector<VddTarget>, DisplayError>;

/// A monitor's rate as the session asked for it, in whole hertz (it asks in millihertz).
[[nodiscard]] std::uint32_t wanted_refresh_hz(const VirtualMonitorConfig& config);

/// The mode a monitor shows, as GDI reports it.
struct ShownMode {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t refresh_hz = 0;

    bool operator==(const ShownMode&) const = default;
};

/// Whether a monitor that shows `shown` already shows what was asked of it, so that no mode need
/// be set: the same size at the same rate.
[[nodiscard]] bool shows_wanted_mode(const ShownMode& shown, const VirtualMonitorConfig& wanted);

/// Gets newly enabled virtual monitors ready: `attempt` finds them on the desktop and gives them
/// their modes. A monitor that has not arrived yet cannot be found at all, and a mode change on a
/// monitor that has just arrived does not always take. So `attempt` runs now and, while it fails
/// that way (`MonitorNotFound`, `ModeChangeFailed`), again every `poll` until `patience` has
/// passed. Its first success is returned, else its last failure. A failure that waiting cannot
/// fix is returned at once.
[[nodiscard]] MonitorSetup settle_monitor_setup(const std::function<MonitorSetup()>& attempt,
                                                std::chrono::milliseconds patience,
                                                std::chrono::milliseconds poll);

} // namespace osplay::engine

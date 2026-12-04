#include "gdi_display_mode_applier.hpp"

#include "../engine_tunables.hpp"
#include "monitor_setup.hpp"
#include "vdd_monitor.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace osplay::engine {
namespace {

using Result = win::Expected<std::vector<std::wstring>, DisplayError>;

DEVMODEW mode_for(const VirtualMonitorConfig& config) {
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    mode.dmPelsWidth = config.width;
    mode.dmPelsHeight = config.height;
    mode.dmDisplayFrequency = static_cast<DWORD>(std::lround(config.refresh_millihertz / 1000.0));
    mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
    return mode;
}

/// Sets every monitor's mode, stored first and applied together so Windows rearranges the desktop
/// once, then reads each one back to confirm it. ModeChangeFailed at the first that does not take.
Result set_modes(const std::vector<std::wstring>& names,
                 std::span<const VirtualMonitorConfig> configs) {
    for (std::size_t i = 0; i < configs.size(); ++i) {
        DEVMODEW mode = mode_for(configs[i]);
        if (ChangeDisplaySettingsExW(names[i].c_str(), &mode, nullptr,
                                     CDS_UPDATEREGISTRY | CDS_NORESET,
                                     nullptr) != DISP_CHANGE_SUCCESSFUL) {
            return Result::failure(DisplayError::ModeChangeFailed);
        }
    }
    if (ChangeDisplaySettingsExW(nullptr, nullptr, nullptr, 0, nullptr) != DISP_CHANGE_SUCCESSFUL) {
        return Result::failure(DisplayError::ModeChangeFailed);
    }

    for (std::size_t i = 0; i < configs.size(); ++i) {
        DEVMODEW current{};
        current.dmSize = sizeof(current);
        if (!EnumDisplaySettingsExW(names[i].c_str(), ENUM_CURRENT_SETTINGS, &current, 0) ||
            current.dmPelsWidth != configs[i].width || current.dmPelsHeight != configs[i].height) {
            return Result::failure(DisplayError::ModeChangeFailed);
        }
    }
    return names;
}

} // namespace

Result GdiDisplayModeApplier::current_monitors() {
    // Only Osplay's own devices: a monitor that another program's device with the same driver
    // shows while these are counted is not one that just arrived for Osplay.
    auto names = vdd_gdi_device_names(VddScope::Osplay);
    if (!names && names.error() == DisplayError::MonitorNotFound) {
        return std::vector<std::wstring>{};
    }
    return names;
}

Result GdiDisplayModeApplier::apply(std::span<const VirtualMonitorConfig> configs,
                                    std::span<const std::wstring> existing) {
    // Enabling the devices returns before Windows has added the monitors to the desktop, and they
    // arrive one by one; the new ones are those that were not there before. A monitor that has
    // just arrived cannot take its mode yet, so every try looks the names up anew. (fork) This
    // used to be tried once: a refusal then rolled the monitor back while Windows was still
    // settling it in, which Windows refuses, and the helper stalled for a minute.
    const auto attempt = [&]() -> Result {
        auto names = current_monitors();
        if (!names) {
            return Result::failure(names.error());
        }
        std::erase_if(names.value(), [&](const std::wstring& name) {
            return std::ranges::find(existing, name) != existing.end();
        });
        if (names.value().size() < configs.size()) {
            return Result::failure(DisplayError::MonitorNotFound);
        }
        names.value().resize(configs.size());
        return set_modes(names.value(), configs);
    };
    return settle_monitor_setup(attempt,
                                std::chrono::milliseconds{kMonitorSetupTimeoutMilliseconds},
                                std::chrono::milliseconds{kMonitorArrivalPollMilliseconds});
}

} // namespace osplay::engine

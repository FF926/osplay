#include "gdi_display_mode_applier.hpp"

#include "../engine_tunables.hpp"
#include "monitor_setup.hpp"
#include "vdd_monitor.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <format>
#include <optional>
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
    mode.dmDisplayFrequency = wanted_refresh_hz(config);
    mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
    return mode;
}

/// The mode a monitor shows now; nullopt while GDI cannot read one.
[[nodiscard]] std::optional<ShownMode> shown_mode(const std::wstring& name) {
    DEVMODEW current{};
    current.dmSize = sizeof(current);
    if (!EnumDisplaySettingsExW(name.c_str(), ENUM_CURRENT_SETTINGS, &current, 0)) {
        return std::nullopt;
    }
    return ShownMode{.width = current.dmPelsWidth,
                     .height = current.dmPelsHeight,
                     .refresh_hz = current.dmDisplayFrequency};
}

/// Whether every monitor already shows its configured mode. A mode GDI cannot read does not count.
[[nodiscard]] bool all_show_wanted_modes(const std::vector<std::wstring>& names,
                                         std::span<const VirtualMonitorConfig> configs) {
    for (std::size_t i = 0; i < configs.size(); ++i) {
        if (!shows_wanted_mode(shown_mode(names[i]).value_or(ShownMode{}), configs[i])) {
            return false;
        }
    }
    return true;
}

std::string describe(const ShownMode& mode) {
    return std::format("{}x{}@{}", mode.width, mode.height, mode.refresh_hz);
}

std::string describe(const VirtualMonitorConfig& config) {
    return std::format("{}x{}@{}", config.width, config.height, wanted_refresh_hz(config));
}

std::string narrow(const std::wstring& text) {
    std::string result(text.size(), '\0');
    // GDI device names are ASCII.
    std::ranges::transform(text, result.begin(), [](wchar_t c) { return static_cast<char>(c); });
    return result;
}

void say(const DisplayLog& log, const osplay_log_level level, const std::string& message) {
    if (log) {
        log(level, message);
    }
}

/// Sets every monitor's mode, stored first and applied together so Windows rearranges the desktop
/// once, then reads each one back to confirm it. ModeChangeFailed at the first that does not take;
/// `log` hears which call Windows did not take, and how it answered.
Result set_modes(const std::vector<std::wstring>& names,
                 std::span<const VirtualMonitorConfig> configs, const DisplayLog& log) {
    for (std::size_t i = 0; i < configs.size(); ++i) {
        DEVMODEW mode = mode_for(configs[i]);
        const LONG stored = ChangeDisplaySettingsExW(names[i].c_str(), &mode, nullptr,
                                                     CDS_UPDATEREGISTRY | CDS_NORESET, nullptr);
        if (stored != DISP_CHANGE_SUCCESSFUL) {
            say(log, OSPLAY_LOG_WARNING,
                std::format("Monitor {}: Windows did not store its mode {} ({}).", narrow(names[i]),
                            describe(configs[i]), stored));
            return Result::failure(DisplayError::ModeChangeFailed);
        }
    }
    const LONG applied = ChangeDisplaySettingsExW(nullptr, nullptr, nullptr, 0, nullptr);
    if (applied != DISP_CHANGE_SUCCESSFUL) {
        say(log, OSPLAY_LOG_WARNING,
            std::format("Windows did not apply the desktop's modes ({}).", applied));
        return Result::failure(DisplayError::ModeChangeFailed);
    }

    for (std::size_t i = 0; i < configs.size(); ++i) {
        const std::optional<ShownMode> current = shown_mode(names[i]);
        if (!current || current->width != configs[i].width ||
            current->height != configs[i].height) {
            say(log, OSPLAY_LOG_WARNING,
                std::format("Monitor {} shows {} after the change, not {}.", narrow(names[i]),
                            current ? describe(*current) : std::string("no mode"),
                            describe(configs[i])));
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
                                    std::span<const std::wstring> existing, const DisplayLog& log) {
    // Enabling the devices returns before Windows has added the monitors to the desktop, and they
    // arrive one by one; the new ones are those that were not there before. Every try looks the
    // names up anew and reads the modes first. A monitor is only set when it does not show its
    // mode yet: the driver starts one in the first configured mode, so there is usually nothing to
    // set, and a change right after the arrival did not always take, which rolled the session
    // back over a monitor that showed the right mode all along. Each set also ends by applying
    // the stored modes of the whole desktop, other programs' displays included.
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
        if (all_show_wanted_modes(names.value(), configs)) {
            for (std::size_t i = 0; i < configs.size(); ++i) {
                say(log, OSPLAY_LOG_INFO,
                    std::format("Monitor {} shows its mode {}; nothing to set.",
                                narrow(names.value()[i]), describe(configs[i])));
            }
            return names;
        }
        return set_modes(names.value(), configs, log);
    };
    return settle_monitor_setup(attempt,
                                std::chrono::milliseconds{kMonitorSetupTimeoutMilliseconds},
                                std::chrono::milliseconds{kMonitorArrivalPollMilliseconds});
}

} // namespace osplay::engine

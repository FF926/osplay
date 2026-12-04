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

DEVMODEW mode_for(const ShownMode& wanted) {
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    mode.dmPelsWidth = wanted.width;
    mode.dmPelsHeight = wanted.height;
    mode.dmDisplayFrequency = wanted.refresh_hz;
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

void restore_foreign_modes(std::span<const ForeignDisplayMode> saved, const DisplayLog& log) {
    if (saved.empty()) {
        return;
    }
    const auto targets = vdd_targets(VddScope::ForeignIndependent);
    if (!targets) {
        return;
    }
    for (const auto& target : targets.value()) {
        const auto old = std::ranges::find_if(saved, [&](const ForeignDisplayMode& entry) {
            return entry.instance == target.instance && entry.target_id == target.target_id;
        });
        const auto current = shown_mode(target.gdi_name);
        if (old == saved.end() || !current || *current == old->mode) {
            continue;
        }

        // Windows can load an old mode for this target when a second MttVDD device starts.
        // Apply the prior mode to this independent source only, without saving it to the registry.
        DEVMODEW mode = mode_for(old->mode);
        const LONG result =
            ChangeDisplaySettingsExW(target.gdi_name.c_str(), &mode, nullptr, 0, nullptr);
        if (result == DISP_CHANGE_SUCCESSFUL && shown_mode(target.gdi_name) == old->mode) {
            say(log, OSPLAY_LOG_INFO,
                std::format("Restored existing virtual monitor {} from {} to {}.",
                            narrow(target.gdi_name), describe(*current), describe(old->mode)));
        } else {
            say(log, OSPLAY_LOG_WARNING,
                std::format("Existing virtual monitor {} did not return to {} ({}).",
                            narrow(target.gdi_name), describe(old->mode), result));
        }
    }
}

/// Changes only newly added monitors that need a mode, using a transient update to each source.
Result ensure_modes(const std::vector<std::wstring>& names,
                    std::span<const VirtualMonitorConfig> configs, const DisplayLog& log) {
    for (std::size_t i = 0; i < configs.size(); ++i) {
        const std::wstring& name = names[i];
        const VirtualMonitorConfig& config = configs[i];
        const auto before = shown_mode(name);
        if (before && shows_wanted_mode(*before, config)) {
            continue;
        }

        // A desktop-wide apply also reloads the stored modes of displays such as EzDisplay's.
        DEVMODEW mode = mode_for({.width = config.width,
                                  .height = config.height,
                                  .refresh_hz = wanted_refresh_hz(config)});
        const LONG applied = ChangeDisplaySettingsExW(name.c_str(), &mode, nullptr, 0, nullptr);
        const auto current = shown_mode(name);
        // GDI can report a different whole-Hz value for an accepted fractional rate. If the
        // call failed, allow Windows to settle into the requested mode on its own.
        if (current && (shows_wanted_mode(*current, config) ||
                        (applied == DISP_CHANGE_SUCCESSFUL && current->width == config.width &&
                         current->height == config.height))) {
            continue;
        }
        if (applied != DISP_CHANGE_SUCCESSFUL) {
            say(log, OSPLAY_LOG_WARNING,
                std::format("Monitor {}: Windows did not apply the temporary mode {} ({}).",
                            narrow(name), describe(config), applied));
        }
        say(log, OSPLAY_LOG_WARNING,
            std::format("Monitor {} shows {} after the change, requested {}.", narrow(name),
                        current ? describe(*current) : std::string("no mode"), describe(config)));
        return Result::failure(DisplayError::ModeChangeFailed);
    }
    for (std::size_t i = 0; i < configs.size(); ++i) {
        say(log, OSPLAY_LOG_INFO,
            std::format("Monitor {} ready for mode {}.", narrow(names[i]), describe(configs[i])));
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

std::vector<ForeignDisplayMode> GdiDisplayModeApplier::foreign_modes() {
    std::vector<ForeignDisplayMode> modes;
    const auto targets = vdd_targets(VddScope::ForeignIndependent);
    if (targets) {
        for (const auto& target : targets.value()) {
            if (const auto mode = shown_mode(target.gdi_name)) {
                modes.push_back(
                    {.instance = target.instance, .target_id = target.target_id, .mode = *mode});
            }
        }
    }
    return modes;
}

Result GdiDisplayModeApplier::apply(std::span<const VirtualMonitorConfig> configs,
                                    std::span<const std::wstring> existing,
                                    std::span<const ForeignDisplayMode> foreign,
                                    const DisplayLog& log) {
    // Enabling the devices returns before Windows has added the monitors to the desktop, and they
    // arrive one by one. Each attempt finds the new independent sources again and checks their
    // current modes. The driver often starts a monitor in its requested mode already.
    const auto attempt = [&]() -> Result {
        restore_foreign_modes(foreign, log);
        auto names = vdd_gdi_device_names(VddScope::OsplayIndependent);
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
        auto result = ensure_modes(names.value(), configs, log);
        restore_foreign_modes(foreign, log);
        return result;
    };
    return settle_monitor_setup(attempt,
                                std::chrono::milliseconds{kMonitorSetupTimeoutMilliseconds},
                                std::chrono::milliseconds{kMonitorArrivalPollMilliseconds});
}

} // namespace osplay::engine

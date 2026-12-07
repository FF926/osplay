#include "gdi_display_mode_applier.hpp"

#include "../engine_tunables.hpp"
#include "display_config.hpp"
#include "monitor_setup.hpp"
#include "vdd_monitor.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace osplay::engine {
namespace {

using Result = MonitorSetup;

struct DesktopDisplay {
    ForeignDisplayMode layout;
    std::wstring name;
    bool physical;
};

DEVMODEW mode_for(const ShownMode& wanted) {
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    mode.dmPelsWidth = wanted.width;
    mode.dmPelsHeight = wanted.height;
    mode.dmDisplayFrequency = wanted.refresh_hz;
    mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
    return mode;
}

[[nodiscard]] std::optional<DEVMODEW> current_settings(const std::wstring& name) {
    DEVMODEW current{};
    current.dmSize = sizeof(current);
    if (!EnumDisplaySettingsExW(name.c_str(), ENUM_CURRENT_SETTINGS, &current, 0)) {
        return std::nullopt;
    }
    return current;
}

ShownMode mode_of(const DEVMODEW& mode) {
    return {.width = mode.dmPelsWidth,
            .height = mode.dmPelsHeight,
            .refresh_hz = mode.dmDisplayFrequency};
}

[[nodiscard]] std::optional<ShownMode> shown_mode(const std::wstring& name) {
    const auto current = current_settings(name);
    return current ? std::optional{mode_of(*current)} : std::nullopt;
}

std::vector<DesktopDisplay> desktop_displays() {
    const auto paths = active_display_paths();
    if (!paths) {
        return {};
    }
    auto virtual_displays = vdd_targets(VddScope::Any);
    std::vector<DesktopDisplay> displays;
    for (const auto& path : *paths) {
        const auto count = std::ranges::count_if(*paths, [&](const DISPLAYCONFIG_PATH_INFO& other) {
            return path.sourceInfo.adapterId.HighPart == other.sourceInfo.adapterId.HighPart &&
                   path.sourceInfo.adapterId.LowPart == other.sourceInfo.adapterId.LowPart &&
                   path.sourceInfo.id == other.sourceInfo.id;
        });
        const auto name = source_gdi_name(path);
        if (count != 1 || !name) {
            continue;
        }
        const auto current = current_settings(*name);
        if (!current) {
            continue;
        }
        std::wstring identity = target_monitor_path(path);
        std::uint32_t target_id = 0;
        bool physical = true;
        if (virtual_displays) {
            const auto match =
                std::ranges::find(virtual_displays.value(), *name, &VddTarget::gdi_name);
            if (match != virtual_displays.value().end()) {
                identity = match->instance;
                target_id = match->target_id;
                physical = false;
            }
        }
        if (!identity.empty()) {
            displays.push_back({.layout = {.instance = std::move(identity),
                                           .target_id = target_id,
                                           .mode = mode_of(*current),
                                           .x = current->dmPosition.x,
                                           .y = current->dmPosition.y},
                                .name = *name,
                                .physical = physical});
        }
    }
    return displays;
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

struct PositionUpdate {
    std::wstring name;
    POINTL position;
};

void apply_desktop_config(ActiveDisplayConfig& config, const DisplayLog& log, const char* change) {
    for (const auto flag : {SDC_VALIDATE, SDC_APPLY}) {
        const LONG result =
            SetDisplayConfig(static_cast<UINT32>(config.paths.size()), config.paths.data(),
                             static_cast<UINT32>(config.modes.size()), config.modes.data(),
                             static_cast<UINT32>(flag | SDC_USE_SUPPLIED_DISPLAY_CONFIG));
        if (result != ERROR_SUCCESS) {
            say(log, OSPLAY_LOG_WARNING, std::format("Windows declined {} ({}).", change, result));
            return;
        }
    }
}

void apply_positions(std::span<const PositionUpdate> updates, const DisplayLog& log) {
    if (updates.empty()) {
        return;
    }
    auto config = active_display_config();
    if (!config) {
        return;
    }
    bool changed = false;
    for (const auto& path : config->paths) {
        const auto name = source_gdi_name(path);
        if (!name || path.sourceInfo.modeInfoIdx >= config->modes.size()) {
            continue;
        }
        const auto update = std::ranges::find(updates, *name, &PositionUpdate::name);
        auto& mode = config->modes.at(path.sourceInfo.modeInfoIdx);
        if (update == updates.end() || mode.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
            continue;
        }
        auto& position = mode.sourceMode.position;
        if (position.x != update->position.x || position.y != update->position.y) {
            position = update->position;
            changed = true;
        }
    }
    if (changed) {
        apply_desktop_config(*config, log, "the desktop positions");
    }
}

void restore_desktop(std::span<const ForeignDisplayMode> saved, const DisplayLog& log) {
    if (saved.empty()) {
        return;
    }
    const auto targets = desktop_displays();
    for (const auto& target : targets) {
        const auto old = std::ranges::find_if(saved, [&](const ForeignDisplayMode& entry) {
            return entry.instance == target.layout.instance &&
                   entry.target_id == target.layout.target_id;
        });
        if (old == saved.end() || target.layout.mode == old->mode) {
            continue;
        }

        // Windows can load an old mode for this target when a second MttVDD device starts.
        // Apply the prior mode to this independent source only, without saving it to the registry.
        DEVMODEW mode = mode_for(old->mode);
        const LONG result =
            ChangeDisplaySettingsExW(target.name.c_str(), &mode, nullptr, 0, nullptr);
        if (result == DISP_CHANGE_SUCCESSFUL && shown_mode(target.name) == old->mode) {
            say(log, OSPLAY_LOG_INFO,
                std::format("Restored monitor {} from {} to {}.", narrow(target.name),
                            describe(target.layout.mode), describe(old->mode)));
        } else {
            say(log, OSPLAY_LOG_WARNING,
                std::format("Monitor {} did not return to {} ({}).", narrow(target.name),
                            describe(old->mode), result));
        }
    }
    std::vector<PositionUpdate> positions;
    for (const auto& target : desktop_displays()) {
        const auto old = std::ranges::find_if(saved, [&](const ForeignDisplayMode& entry) {
            return entry.instance == target.layout.instance &&
                   entry.target_id == target.layout.target_id;
        });
        if (old != saved.end()) {
            positions.push_back({.name = target.name, .position = {.x = old->x, .y = old->y}});
        }
    }
    apply_positions(positions, log);
}

constexpr wchar_t kPositionsKey[] = L"Software\\Osplay\\MonitorPositions";

std::wstring physical_layout_key(std::span<const DesktopDisplay> displays) {
    std::vector<std::wstring> keys;
    for (const auto& display : displays) {
        if (display.physical) {
            const auto& layout = display.layout;
            keys.push_back(std::format(L"{}:{}x{}:{},{}", layout.instance, layout.mode.width,
                                       layout.mode.height, layout.x, layout.y));
        }
    }
    std::ranges::sort(keys);
    std::wstring result;
    for (const auto& key : keys) {
        result += L'|';
        result += key;
    }
    return result;
}

std::wstring position_key(const VddTarget& target, const std::wstring& physical) {
    return std::format(L"{}:{}{}", target.instance, target.target_id, physical);
}

bool fits(const DesktopDisplay& display, POINTL position, std::span<const DesktopDisplay> others) {
    bool touches = false;
    const auto left = static_cast<std::int64_t>(position.x);
    const auto top = static_cast<std::int64_t>(position.y);
    for (const auto& other : others) {
        if (display.name == other.name) {
            continue;
        }
        const auto x = static_cast<std::int64_t>(other.layout.x);
        const auto y = static_cast<std::int64_t>(other.layout.y);
        const auto width = std::min(left + display.layout.mode.width, x + other.layout.mode.width) -
                           std::max(left, x);
        const auto height =
            std::min(top + display.layout.mode.height, y + other.layout.mode.height) -
            std::max(top, y);
        if (width > 0 && height > 0) {
            return false;
        }
        touches |= (width > 0 && height == 0) || (width == 0 && height > 0);
    }
    return touches;
}

void restore_positions(std::span<const VddTarget> targets, const DisplayLog& log) {
    const auto displays = desktop_displays();
    const auto physical = physical_layout_key(displays);
    if (physical.empty()) {
        return;
    }
    std::vector<PositionUpdate> updates;
    for (const auto& target : targets) {
        const auto display = std::ranges::find(displays, target.gdi_name, &DesktopDisplay::name);
        const auto key = position_key(target, physical);
        POINTL position{};
        DWORD size = sizeof(position);
        if (display != displays.end() &&
            RegGetValueW(HKEY_CURRENT_USER, kPositionsKey, key.c_str(), RRF_RT_REG_BINARY, nullptr,
                         &position, &size) == ERROR_SUCCESS &&
            size == sizeof(position) && fits(*display, position, displays)) {
            updates.push_back({.name = target.gdi_name, .position = position});
        }
    }
    apply_positions(updates, log);
}

/// Changes only newly added monitors that need a mode, using a transient update to each source.
win::Status<DisplayError> ensure_modes(std::span<const VddTarget> targets,
                                       std::span<const VirtualMonitorConfig> configs,
                                       const DisplayLog& log) {
    for (std::size_t i = 0; i < configs.size(); ++i) {
        const std::wstring& name = targets[i].gdi_name;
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
        return win::Status<DisplayError>::failure(DisplayError::ModeChangeFailed);
    }
    for (std::size_t i = 0; i < configs.size(); ++i) {
        say(log, OSPLAY_LOG_INFO,
            std::format("Monitor {} ready for mode {}.", narrow(targets[i].gdi_name),
                        describe(configs[i])));
    }
    return win::Status<DisplayError>::ok();
}

} // namespace

Result GdiDisplayModeApplier::current_monitors() {
    // Only Osplay's own devices: a monitor that another program's device with the same driver
    // shows while these are counted is not one that just arrived for Osplay.
    auto targets = vdd_targets(VddScope::Osplay);
    if (!targets && targets.error() == DisplayError::MonitorNotFound) {
        return std::vector<VddTarget>{};
    }
    return targets;
}

std::vector<ForeignDisplayMode> GdiDisplayModeApplier::foreign_modes() {
    std::vector<ForeignDisplayMode> modes;
    for (auto& target : desktop_displays()) {
        modes.push_back(std::move(target.layout));
    }
    return modes;
}

void GdiDisplayModeApplier::prepare_removal(std::span<const VddTarget> targets,
                                            const DisplayLog& log) {
    if (targets.empty()) {
        return;
    }
    const auto displays = desktop_displays();
    const auto physical = physical_layout_key(displays);
    for (const auto& target : targets) {
        if (const auto display =
                std::ranges::find_if(displays,
                                     [&](const DesktopDisplay& item) {
                                         return item.layout.instance == target.instance &&
                                                item.layout.target_id == target.target_id;
                                     });
            !physical.empty() && display != displays.end()) {
            const POINTL position{.x = display->layout.x, .y = display->layout.y};
            const auto key = position_key(target, physical);
            const auto result = RegSetKeyValueW(HKEY_CURRENT_USER, kPositionsKey, key.c_str(),
                                                REG_BINARY, &position, sizeof(position));
            if (result != ERROR_SUCCESS) {
                say(log, OSPLAY_LOG_WARNING,
                    std::format("Could not save monitor position ({}).", result));
            }
        }
    }
    if (auto config = active_display_config()) {
        const auto removed = std::erase_if(config->paths, [&](const DISPLAYCONFIG_PATH_INFO& path) {
            return std::ranges::any_of(
                targets, [&](const VddTarget& target) { return matches_vdd_target(path, target); });
        });
        if (removed != 0 && !config->paths.empty()) {
            // Remove the departing paths while their adapters still exist. The saved modes and
            // source positions of the remaining displays are passed back to Windows unchanged.
            apply_desktop_config(*config, log, "removing the session's desktop paths");
        }
    }
}

void GdiDisplayModeApplier::restore_modes(std::span<const ForeignDisplayMode> foreign,
                                          const DisplayLog& log) {
    restore_desktop(foreign, log);
}

Result GdiDisplayModeApplier::apply(std::span<const VirtualMonitorConfig> configs,
                                    std::span<const VddTarget> existing,
                                    std::span<const ForeignDisplayMode> foreign,
                                    const DisplayLog& log) {
    // Enabling the devices returns before Windows has added the monitors to the desktop, and they
    // arrive one by one. Each attempt finds the new independent sources again and checks their
    // current modes. The driver often starts a monitor in its requested mode already.
    const auto attempt = [&]() -> Result {
        restore_desktop(foreign, log);
        auto targets = vdd_targets(VddScope::OsplayIndependent);
        if (!targets) {
            return Result::failure(targets.error());
        }
        std::erase_if(targets.value(), [&](const VddTarget& target) {
            return std::ranges::any_of(
                existing, [&](const VddTarget& known) { return same_vdd_target(known, target); });
        });
        if (targets.value().size() < configs.size()) {
            return Result::failure(DisplayError::MonitorNotFound);
        }
        targets.value().resize(configs.size());
        const auto result = ensure_modes(targets.value(), configs, log);
        restore_desktop(foreign, log);
        if (!result) {
            return Result::failure(result.error());
        }
        restore_positions(targets.value(), log);
        return targets;
    };
    return settle_monitor_setup(attempt,
                                std::chrono::milliseconds{kMonitorSetupTimeoutMilliseconds},
                                std::chrono::milliseconds{kMonitorArrivalPollMilliseconds});
}

} // namespace osplay::engine

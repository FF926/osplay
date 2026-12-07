#include "vdd_monitor.hpp"

#include "display_config.hpp"

#include <osplay/win/vdd_device_lookup.hpp>

#include <windows.h>

#include <algorithm>
#include <cwchar>
#include <iterator>
#include <span>
#include <string>
#include <utility>

namespace osplay::engine {
namespace {

/// The adapter's device interface path starts with its instance ID in this form:
/// ROOT\DISPLAY\0000 -> \\?\ROOT#DISPLAY#0000#
std::wstring interface_path_prefix(const std::wstring& instance) {
    std::wstring prefix = L"\\\\?\\";
    for (const wchar_t c : instance) {
        prefix.push_back(c == L'\\' ? L'#' : c);
    }
    prefix.push_back(L'#');
    return prefix;
}

bool same_adapter(const LUID& left, const LUID& right) {
    return left.HighPart == right.HighPart && left.LowPart == right.LowPart;
}

bool adapter_matches(const LUID& id, const std::wstring& prefix) {
    DISPLAYCONFIG_ADAPTER_NAME adapter{
        .header = {.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME,
                   .size = static_cast<UINT32>(sizeof(DISPLAYCONFIG_ADAPTER_NAME)),
                   .adapterId = id,
                   .id = 0},
        .adapterDevicePath = {},
    };
    return DisplayConfigGetDeviceInfo(&adapter.header) == ERROR_SUCCESS &&
           _wcsnicmp(std::data(adapter.adapterDevicePath), prefix.c_str(), prefix.size()) == 0;
}

/// A cloned target shares a source mode with another path on the desktop.
bool has_independent_source(const DISPLAYCONFIG_PATH_INFO& path,
                            std::span<const DISPLAYCONFIG_PATH_INFO> active_paths) {
    return same_adapter(path.sourceInfo.adapterId, path.targetInfo.adapterId) &&
           std::ranges::count_if(active_paths, [&](const DISPLAYCONFIG_PATH_INFO& other) {
               return same_adapter(path.sourceInfo.adapterId, other.sourceInfo.adapterId) &&
                      path.sourceInfo.id == other.sourceInfo.id;
           }) == 1;
}

/// Active displays driven by this adapter, ordered by connector index.
std::vector<VddTarget> find_targets(const std::wstring& instance,
                                    std::span<const DISPLAYCONFIG_PATH_INFO> paths,
                                    VddScope scope) {
    const std::wstring prefix = interface_path_prefix(instance);
    std::vector<VddTarget> found;
    for (const DISPLAYCONFIG_PATH_INFO& path : paths) {
        if ((scope == VddScope::OsplayIndependent || scope == VddScope::ForeignIndependent) &&
            !has_independent_source(path, paths)) {
            continue;
        }
        const LUID adapter_id =
            scope == VddScope::Any ? path.sourceInfo.adapterId : path.targetInfo.adapterId;
        if (!adapter_matches(adapter_id, prefix)) {
            continue;
        }
        if (auto name = source_gdi_name(path)) {
            found.push_back({.instance = instance,
                             .target_id = path.targetInfo.id,
                             .gdi_name = std::move(*name)});
        }
    }
    std::ranges::sort(found, {}, &VddTarget::target_id);
    return found;
}

} // namespace

bool same_vdd_target(const VddTarget& left, const VddTarget& right) {
    return left.instance == right.instance && left.target_id == right.target_id;
}

bool matches_vdd_target(const DISPLAYCONFIG_PATH_INFO& path, const VddTarget& target) {
    return path.targetInfo.id == target.target_id &&
           adapter_matches(path.targetInfo.adapterId, interface_path_prefix(target.instance));
}

win::Expected<std::vector<VddTarget>, DisplayError> vdd_targets(VddScope scope) {
    using Result = win::Expected<std::vector<VddTarget>, DisplayError>;
    std::vector<std::wstring> instances;
    for (const std::wstring& instance : win::device_instances(win::kVddHardwareId)) {
        if (scope == VddScope::Any ||
            win::is_osplay_device(instance) == (scope != VddScope::ForeignIndependent)) {
            instances.push_back(instance);
        }
    }
    if (instances.empty()) {
        return Result::failure(DisplayError::VddNotInstalled);
    }
    const auto paths = active_display_paths();
    if (!paths) {
        return Result::failure(DisplayError::MonitorNotFound);
    }
    // The helper gives every monitor its own device and enables them in this order.
    std::vector<VddTarget> targets;
    for (const std::wstring& instance : instances) {
        auto found = find_targets(instance, *paths, scope);
        targets.insert(targets.end(), std::make_move_iterator(found.begin()),
                       std::make_move_iterator(found.end()));
    }
    if (targets.empty()) {
        return Result::failure(DisplayError::MonitorNotFound);
    }
    return targets;
}

win::Expected<std::vector<std::wstring>, DisplayError> vdd_gdi_device_names(VddScope scope) {
    using Result = win::Expected<std::vector<std::wstring>, DisplayError>;
    auto targets = vdd_targets(scope);
    if (!targets) {
        return Result::failure(targets.error());
    }
    std::vector<std::wstring> names;
    names.reserve(targets.value().size());
    for (auto& target : targets.value()) {
        names.push_back(std::move(target.gdi_name));
    }
    return names;
}

} // namespace osplay::engine

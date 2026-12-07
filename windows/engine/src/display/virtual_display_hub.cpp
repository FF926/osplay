#include "virtual_display_hub.hpp"

#include <algorithm>
#include <exception>
#include <utility>

namespace osplay::engine {

namespace helper = win::helper;

namespace {

std::uint8_t device_bit(std::size_t index) {
    return static_cast<std::uint8_t>(1U << index);
}

} // namespace

VirtualDisplayHub::VirtualDisplayHub(std::unique_ptr<HelperChannel> channel,
                                     std::unique_ptr<DisplayModeApplier> mode_applier)
    : channel_(std::move(channel)), mode_applier_(std::move(mode_applier)) {}

win::Expected<std::vector<std::wstring>, DisplayError>
VirtualDisplayHub::create_monitors(const void* owner, std::span<const VirtualMonitorConfig> configs,
                                   const DisplayLog& log) {
    using Result = win::Expected<std::vector<std::wstring>, DisplayError>;
    const std::vector<VirtualMonitorConfig> monitors(configs.begin(), configs.end());
    if (!helper::is_valid(monitors)) {
        return Result::failure(DisplayError::InvalidArgument);
    }
    const std::scoped_lock lock(mutex_);
    if (const auto released = release(owner, log); !released) {
        return Result::failure(released.error());
    }
    std::vector<std::size_t> picked;
    for (std::size_t index = 0; index < slots_.size() && picked.size() < monitors.size(); ++index) {
        if (slots_.at(index).owner == nullptr) {
            picked.push_back(index);
        }
    }
    if (picked.size() < monitors.size()) {
        return Result::failure(DisplayError::NoMonitorLeft);
    }
    for (std::size_t i = 0; i < picked.size(); ++i) {
        slots_.at(picked[i]) = Slot{.owner = owner, .config = monitors[i], .target = std::nullopt};
    }
    used_ = static_cast<std::size_t>(
        std::ranges::count_if(slots_, [](const Slot& slot) { return slot.owner != nullptr; }));

    const auto foreign = mode_applier_->foreign_modes();
    // Every device reads the same settings when it starts, so they list every mode in use.
    if (const auto configured =
            send_expecting_ok({.command = helper::Command::Configure, .monitors = modes_in_use()});
        !configured) {
        forget(owner);
        return Result::failure(configured.error());
    }
    // The new monitors are the ones that were not there before their devices started.
    const auto before = mode_applier_->current_monitors();
    if (!before) {
        forget(owner);
        return Result::failure(before.error());
    }
    // Devices are enabled ONE PER REQUEST (issue #30): devices enabled together start in one
    // shared driver process until their next start, and the second monitor then offers only the
    // first one's modes. One request per device gives each new device a fresh process of its own.
    for (const auto picked_index : picked) {
        if (const auto enabled = send_expecting_ok({.command = helper::Command::Enable,
                                                    .monitors = {},
                                                    .devices = device_bit(picked_index)});
            !enabled) {
            static_cast<void>(release(owner, log));
            mode_applier_->restore_modes(foreign, log);
            return Result::failure(enabled.error());
        }
    }
    // A new monitor gets a mode of Windows' choosing; the exact modes are set from the user
    // session, unless it already shows the right one.
    auto applied = mode_applier_->apply(monitors, before.value(), foreign, log);
    if (!applied) {
        // Monitors with the wrong size are worse than none: remove them and report why.
        static_cast<void>(release(owner, log));
        mode_applier_->restore_modes(foreign, log);
        return Result::failure(applied.error());
    }
    std::vector<std::wstring> names;
    names.reserve(picked.size());
    for (std::size_t i = 0; i < picked.size(); ++i) {
        auto& target = applied.value().at(i);
        names.push_back(target.gdi_name);
        slots_.at(picked[i]).target = std::move(target);
    }
    return names;
}

win::Status<DisplayError> VirtualDisplayHub::remove_monitors(const void* owner,
                                                             const DisplayLog& log) {
    const std::scoped_lock lock(mutex_);
    return release(owner, log);
}

win::Expected<VirtualMonitorStatus, DisplayError> VirtualDisplayHub::status() {
    using Result = win::Expected<VirtualMonitorStatus, DisplayError>;
    const std::scoped_lock lock(mutex_);
    const auto response = send({.command = helper::Command::Status, .monitors = {}});
    if (!response) {
        return Result::failure(response.error());
    }
    if (response.value().result != helper::ResultCode::Ok) {
        return Result::failure(to_display_error(response.value().result));
    }
    return response.value().status;
}

std::size_t VirtualDisplayHub::free_monitors() const {
    return slots_.size() - used_.load();
}

win::Status<DisplayError> VirtualDisplayHub::release(const void* owner, const DisplayLog& log) {
    const std::uint8_t devices = devices_of(owner);
    if (devices == 0) {
        return win::Status<DisplayError>::ok();
    }
    std::vector<VddTarget> targets;
    for (const Slot& slot : slots_) {
        if (slot.owner == owner && slot.target) {
            targets.push_back(*slot.target);
        }
    }
    const auto retained = mode_applier_->foreign_modes();
    mode_applier_->prepare_removal(targets, log);
    forget(owner);
    const auto status = send_expecting_ok(
        {.command = helper::Command::Disable, .monitors = {}, .devices = devices});
    mode_applier_->restore_modes(retained, log);
    return status;
}

void VirtualDisplayHub::forget(const void* owner) {
    for (Slot& slot : slots_) {
        if (slot.owner == owner) {
            slot = Slot{};
        }
    }
    used_ = static_cast<std::size_t>(
        std::ranges::count_if(slots_, [](const Slot& slot) { return slot.owner != nullptr; }));
}

std::uint8_t VirtualDisplayHub::devices_of(const void* owner) const {
    std::uint8_t devices = 0;
    for (std::size_t index = 0; index < slots_.size(); ++index) {
        if (slots_.at(index).owner == owner) {
            devices |= device_bit(index);
        }
    }
    return devices;
}

std::vector<VirtualMonitorConfig> VirtualDisplayHub::modes_in_use() const {
    std::vector<VirtualMonitorConfig> modes;
    for (const Slot& slot : slots_) {
        if (slot.owner != nullptr) {
            modes.push_back(slot.config);
        }
    }
    return modes;
}

win::Expected<helper::Response, DisplayError>
VirtualDisplayHub::send(const helper::Request& request) {
    using Result = win::Expected<helper::Response, DisplayError>;
    const helper::Bytes encoded = helper::encode(request);
    const auto reply = channel_->transact(encoded);
    if (!reply) {
        return Result::failure(reply.error());
    }
    const auto response = helper::decode_response(reply.value());
    if (!response) {
        return Result::failure(DisplayError::ProtocolMismatch);
    }
    return response.value();
}

win::Status<DisplayError> VirtualDisplayHub::send_expecting_ok(const helper::Request& request) {
    const auto response = send(request);
    if (!response) {
        return win::Status<DisplayError>::failure(response.error());
    }
    if (response.value().result != helper::ResultCode::Ok) {
        return win::Status<DisplayError>::failure(to_display_error(response.value().result));
    }
    return win::Status<DisplayError>::ok();
}

HubVirtualDisplays::HubVirtualDisplays(std::shared_ptr<VirtualDisplayHub> hub, DisplayLog log)
    : hub_(std::move(hub)), log_(std::move(log)) {}

HubVirtualDisplays::~HubVirtualDisplays() {
    try {
        // A helper that cannot be reached removes the monitors itself when the last session
        // closes its connection.
        static_cast<void>(hub_->remove_monitors(this, log_));
    } catch (...) {
        // Only allocation or locking can throw here, and a session that cannot let its monitors
        // go is unrecoverable; this makes the implicit terminate explicit.
        std::terminate();
    }
}

win::Expected<std::vector<std::wstring>, DisplayError>
HubVirtualDisplays::create_monitors(std::span<const VirtualMonitorConfig> configs) {
    auto created = hub_->create_monitors(this, configs, log_);
    own_ = created ? configs.size() : 0;
    return created;
}

win::Status<DisplayError> HubVirtualDisplays::remove_monitors() {
    own_ = 0;
    return hub_->remove_monitors(this, log_);
}

win::Expected<VirtualMonitorStatus, DisplayError> HubVirtualDisplays::status() {
    return hub_->status();
}

std::size_t HubVirtualDisplays::available_monitors() const {
    return hub_->free_monitors() + own_.load();
}

DisplayError to_display_error(helper::ResultCode code) {
    switch (code) {
    case helper::ResultCode::VddNotInstalled:
        return DisplayError::VddNotInstalled;
    case helper::ResultCode::DeviceControlFailed:
        return DisplayError::DeviceControlFailed;
    case helper::ResultCode::ConfigWriteFailed:
        return DisplayError::ConfigWriteFailed;
    case helper::ResultCode::UnsupportedVersion:
        return DisplayError::ProtocolMismatch;
    case helper::ResultCode::ValueOutOfRange:
        return DisplayError::InvalidArgument;
    case helper::ResultCode::Ok:
    case helper::ResultCode::MalformedRequest:
    case helper::ResultCode::UnknownCommand:
    case helper::ResultCode::NotConfigured:
        return DisplayError::Rejected;
    }
    return DisplayError::Rejected;
}

} // namespace osplay::engine

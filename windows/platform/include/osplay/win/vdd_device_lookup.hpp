#pragma once

// Windows-only: locates the Virtual Display Driver's devices. Used by the helper (to add, enable
// and disable them) and by the engine (to find the displays they create).

#include <windows.h>

#include <setupapi.h>

#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace osplay::win {

/// Hardware ID the driver's root-enumerated devices are installed with (MttVDD.inf).
inline constexpr const wchar_t* kVddHardwareId = L"Root\\MttVDD";

/// Other programs install devices with this driver too, under the same hardware ID. A device is
/// Osplay's to use and control only when it carries Osplay's owner mark: this value under its
/// Device Parameters key, which the helper writes to every device it creates and to no other.
inline constexpr const wchar_t* kVddDeviceOwnerValue = L"ManagedBy";
inline constexpr const wchar_t* kVddDeviceOwner = L"Osplay";

/// The display adapter device class (GUID_DEVCLASS_DISPLAY in devguid.h).
inline constexpr GUID kDisplayDeviceClass{
    .Data1 = 0x4d36e968,
    .Data2 = 0xe325,
    .Data3 = 0x11ce,
    .Data4 = {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};

struct DeviceInfoSetDeleter {
    void operator()(HDEVINFO set) const noexcept { SetupDiDestroyDeviceInfoList(set); }
};
using DeviceInfoSet = std::unique_ptr<std::remove_pointer_t<HDEVINFO>, DeviceInfoSetDeleter>;

struct FoundDevice {
    DeviceInfoSet set;
    SP_DEVINFO_DATA data{};
};

/// Instance IDs (e.g. ROOT\DISPLAY\0000) of the present (enabled or disabled) devices with the
/// given hardware ID, sorted, so the order stays the same while devices are only added.
[[nodiscard]] std::vector<std::wstring> device_instances(const wchar_t* hardware_id);

/// The present device with this instance ID, if any.
[[nodiscard]] std::optional<FoundDevice> open_device(const std::wstring& instance_id);

/// Whether Osplay created this device: it carries Osplay's owner mark. False for a device that
/// was never marked, whoever made it, so that it stays untouched.
[[nodiscard]] bool is_osplay_device(const std::wstring& instance_id);

} // namespace osplay::win

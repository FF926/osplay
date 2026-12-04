#pragma once

#include "virtual_display_hub.hpp"

namespace osplay::engine {

/// Finds the Virtual Display Driver's monitors through the CCD API and makes sure each new one
/// shows its mode: a monitor that already does is left alone, any other gets its mode with
/// ChangeDisplaySettingsExW (all at once) and is read back to confirm it. Monitors of other
/// sessions keep their modes. A monitor that has not arrived yet, or whose mode change did not
/// take, is tried again (monitor_setup.hpp).
class GdiDisplayModeApplier final : public DisplayModeApplier {
public:
    win::Expected<std::vector<std::wstring>, DisplayError> current_monitors() override;
    win::Expected<std::vector<std::wstring>, DisplayError>
    apply(std::span<const VirtualMonitorConfig> configs, std::span<const std::wstring> existing,
          const DisplayLog& log) override;
};

} // namespace osplay::engine

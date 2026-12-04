#pragma once

#include "virtual_display_hub.hpp"

namespace osplay::engine {

/// Finds independent Osplay display sources through the CCD API. A newly added source that needs
/// a mode gets a temporary per-source ChangeDisplaySettingsExW update with readback. A source
/// that has yet to appear independently, or whose mode change is refused, is retried.
class GdiDisplayModeApplier final : public DisplayModeApplier {
public:
    win::Expected<std::vector<std::wstring>, DisplayError> current_monitors() override;
    std::vector<ForeignDisplayMode> foreign_modes() override;
    win::Expected<std::vector<std::wstring>, DisplayError>
    apply(std::span<const VirtualMonitorConfig> configs, std::span<const std::wstring> existing,
          std::span<const ForeignDisplayMode> foreign, const DisplayLog& log) override;
};

} // namespace osplay::engine

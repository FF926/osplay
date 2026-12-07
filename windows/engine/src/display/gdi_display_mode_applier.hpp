#pragma once

#include "virtual_display_hub.hpp"

namespace osplay::engine {

/// Finds independent Osplay display sources through the CCD API. A newly added source that needs
/// a mode gets a temporary per-source ChangeDisplaySettingsExW update with readback. A source
/// that has yet to appear independently, or whose mode change is refused, is retried.
class GdiDisplayModeApplier final : public DisplayModeApplier {
public:
    win::Expected<std::vector<VddTarget>, DisplayError> current_monitors() override;
    std::vector<ForeignDisplayMode> foreign_modes() override;
    win::Expected<std::vector<VddTarget>, DisplayError>
    apply(std::span<const VirtualMonitorConfig> configs, std::span<const VddTarget> existing,
          std::span<const ForeignDisplayMode> foreign, const DisplayLog& log) override;
    void prepare_removal(std::span<const VddTarget> targets, const DisplayLog& log) override;
    void restore_modes(std::span<const ForeignDisplayMode> foreign, const DisplayLog& log) override;
};

} // namespace osplay::engine

#pragma once

#include <osplay/win/helper_request_handler.hpp>

namespace osplay::helper {

/// Keeps vdd_settings.xml where the driver looks for it: the directory in the driver's VDDPATH
/// registry value, or C:\VirtualDisplayDriver. Other programs' devices read the same file, so what
/// they put into it is read back before Osplay replaces the file, atomically.
class VddSettingsFile final : public win::helper::SettingsStore {
public:
    explicit VddSettingsFile(win::helper::HelperLog& log) : log_(log) {}

    std::string read() override;
    bool write(const std::string& contents) override;
    /// Deletes the file, and its directory when nothing else is in it (uninstall).
    bool remove();

private:
    win::helper::HelperLog& log_;
};

} // namespace osplay::helper

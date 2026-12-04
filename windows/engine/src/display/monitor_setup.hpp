#pragma once

#include "virtual_display_provider.hpp"

#include <chrono>
#include <functional>
#include <string>
#include <vector>

namespace osplay::engine {

/// GDI names of monitors on the desktop, or why none could be given.
using MonitorSetup = win::Expected<std::vector<std::wstring>, DisplayError>;

/// Gets newly enabled virtual monitors ready: `attempt` finds them on the desktop and sets their
/// modes. Windows adds a monitor to the desktop before it can take its mode, and refuses the
/// change for a moment after it has arrived; a monitor that has not arrived yet cannot be found
/// at all. So `attempt` runs now and, while it fails that way, again every `poll` until `patience`
/// has passed. Its first success is returned, else its last failure. A failure that waiting
/// cannot fix is returned at once.
[[nodiscard]] MonitorSetup settle_monitor_setup(const std::function<MonitorSetup()>& attempt,
                                                std::chrono::milliseconds patience,
                                                std::chrono::milliseconds poll);

} // namespace osplay::engine

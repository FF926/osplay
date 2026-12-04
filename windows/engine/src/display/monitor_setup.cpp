#include "monitor_setup.hpp"

#include <chrono>
#include <thread>

namespace osplay::engine {
namespace {

/// Whether trying again later can be all that was missing.
bool waiting_can_fix(DisplayError error) {
    return error == DisplayError::MonitorNotFound || error == DisplayError::ModeChangeFailed;
}

} // namespace

MonitorSetup settle_monitor_setup(const std::function<MonitorSetup()>& attempt,
                                  const std::chrono::milliseconds patience,
                                  const std::chrono::milliseconds poll) {
    const auto deadline = std::chrono::steady_clock::now() + patience;
    for (;;) {
        MonitorSetup result = attempt();
        if (result || !waiting_can_fix(result.error()) ||
            std::chrono::steady_clock::now() >= deadline) {
            return result;
        }
        std::this_thread::sleep_for(poll);
    }
}

} // namespace osplay::engine

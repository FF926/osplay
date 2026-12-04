#include "../src/display/monitor_setup.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace {

using osplay::engine::DisplayError;
using osplay::engine::MonitorSetup;
using osplay::engine::settle_monitor_setup;
using namespace std::chrono_literals;

constexpr std::chrono::milliseconds kPatience{200};
constexpr std::chrono::milliseconds kSoon{5};

/// Refuses with the given errors in turn, then names one monitor; counts how often it ran.
class Attempts {
public:
    explicit Attempts(std::vector<DisplayError> refusals) : refusals_(std::move(refusals)) {}

    MonitorSetup next() {
        ++calls;
        const auto refused = static_cast<std::size_t>(calls);
        if (refused <= refusals_.size()) {
            return MonitorSetup::failure(refusals_.at(refused - 1));
        }
        return std::vector<std::wstring>{L"\\\\.\\DISPLAY9"};
    }

    int calls = 0;

private:
    std::vector<DisplayError> refusals_;
};

std::vector<DisplayError> repeat(DisplayError error, std::size_t times) {
    return std::vector<DisplayError>(times, error);
}

TEST(MonitorSetup, ReturnsWhatTheFirstTryGives) {
    Attempts attempts({});
    const MonitorSetup names =
        settle_monitor_setup([&] { return attempts.next(); }, kPatience, kSoon);

    ASSERT_TRUE(names.has_value());
    EXPECT_EQ(names.value(), std::vector<std::wstring>{L"\\\\.\\DISPLAY9"});
    EXPECT_EQ(attempts.calls, 1);
}

TEST(MonitorSetup, LooksAgainWhileTheMonitorHasNotArrived) {
    Attempts attempts(repeat(DisplayError::MonitorNotFound, 3));

    const MonitorSetup names =
        settle_monitor_setup([&] { return attempts.next(); }, kPatience, kSoon);

    ASSERT_TRUE(names.has_value());
    EXPECT_EQ(names.value().size(), 1U);
    EXPECT_EQ(attempts.calls, 4);
}

TEST(MonitorSetup, SetsTheModeAgainWhileWindowsRefusesIt) {
    // Windows takes a moment to settle a monitor in, and refuses its mode until then.
    Attempts attempts(repeat(DisplayError::ModeChangeFailed, 2));

    const MonitorSetup names =
        settle_monitor_setup([&] { return attempts.next(); }, kPatience, kSoon);

    ASSERT_TRUE(names.has_value());
    EXPECT_EQ(attempts.calls, 3);
}

TEST(MonitorSetup, GivesUpAfterItsPatienceWithTheLastRefusal) {
    Attempts attempts(repeat(DisplayError::ModeChangeFailed, 1000));
    const auto began = std::chrono::steady_clock::now();

    const MonitorSetup names =
        settle_monitor_setup([&] { return attempts.next(); }, kPatience, kSoon);

    EXPECT_FALSE(names.has_value());
    EXPECT_EQ(names.error(), DisplayError::ModeChangeFailed);
    EXPECT_GE(attempts.calls, 3);
    // It waited as long as it was told to, and not a moment less.
    EXPECT_GE(std::chrono::steady_clock::now() - began, kPatience);
}

TEST(MonitorSetup, ReturnsAtOnceWhatWaitingCannotFix) {
    Attempts attempts(repeat(DisplayError::VddNotInstalled, 1000));

    const MonitorSetup names =
        settle_monitor_setup([&] { return attempts.next(); }, kPatience, kSoon);

    EXPECT_FALSE(names.has_value());
    EXPECT_EQ(names.error(), DisplayError::VddNotInstalled);
    EXPECT_EQ(attempts.calls, 1);
}

} // namespace

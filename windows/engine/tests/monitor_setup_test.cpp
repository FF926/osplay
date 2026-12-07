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
using osplay::engine::ShownMode;
using osplay::engine::shows_wanted_mode;
using osplay::engine::VddTarget;
using osplay::engine::VirtualMonitorConfig;
using osplay::engine::wanted_refresh_hz;
using namespace std::chrono_literals;

// const, not constexpr: MSVC rejects a constant MonitorConfig, whose gpu_name is a std::string.
const VirtualMonitorConfig kMac{
    .width = 3456, .height = 2234, .refresh_millihertz = 120'000, .gpu_name = ""};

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
        return std::vector<VddTarget>{
            {.instance = L"ROOT\\DISPLAY\\0009", .target_id = 256, .gdi_name = L"\\\\.\\DISPLAY9"}};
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
    ASSERT_EQ(names.value().size(), 1U);
    EXPECT_EQ(names.value().front().gdi_name, L"\\\\.\\DISPLAY9");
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

TEST(MonitorSetup, SetsTheModeAgainWhileTheChangeDoesNotTake) {
    // A mode change right after a monitor has arrived does not always take.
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

TEST(ShownMode, NeedsNoSetWhenItIsWhatWasAsked) {
    EXPECT_TRUE(shows_wanted_mode({.width = 3456, .height = 2234, .refresh_hz = 120}, kMac));
}

TEST(ShownMode, NeedsASetAtAnotherSizeOrRate) {
    // Windows gives a new monitor a mode of its own choosing first.
    EXPECT_FALSE(shows_wanted_mode({.width = 800, .height = 600, .refresh_hz = 120}, kMac));
    EXPECT_FALSE(shows_wanted_mode({.width = 3456, .height = 2234, .refresh_hz = 60}, kMac));
}

TEST(ShownMode, NeedsASetWhileNoModeCanBeRead) {
    EXPECT_FALSE(shows_wanted_mode(ShownMode{}, kMac));
}

TEST(ShownMode, RoundsTheAskedRateToWholeHertz) {
    const VirtualMonitorConfig ntsc{
        .width = 3456, .height = 2234, .refresh_millihertz = 119'880, .gpu_name = ""};

    EXPECT_EQ(wanted_refresh_hz(ntsc), 120U);
    EXPECT_TRUE(shows_wanted_mode({.width = 3456, .height = 2234, .refresh_hz = 120}, ntsc));
}

} // namespace

#include "../src/display/virtual_display_hub.hpp"

#include <gtest/gtest.h>

#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

using osplay::engine::DisplayError;
using osplay::engine::DisplayLog;
using osplay::engine::DisplayModeApplier;
using osplay::engine::ForeignDisplayMode;
using osplay::engine::HelperChannel;
using osplay::engine::HubVirtualDisplays;
using osplay::engine::VddTarget;
using osplay::engine::VirtualDisplayHub;
using osplay::engine::VirtualMonitorConfig;
namespace helper = osplay::win::helper;
namespace win = osplay::win;

/// Records requests and answers each with the next queued reply, or Ok when none is queued.
class FakeChannel final : public HelperChannel {
public:
    std::vector<helper::Request> requests;
    std::deque<win::Expected<helper::Bytes, DisplayError>> replies;
    std::function<void(helper::Command)> on_request;

    win::Expected<helper::Bytes, DisplayError>
    transact(std::span<const std::uint8_t> request) override {
        const auto decoded = helper::decode_request(request);
        EXPECT_TRUE(decoded.has_value());
        if (decoded) {
            requests.push_back(decoded.value());
            if (on_request) {
                on_request(decoded.value().command);
            }
        }
        if (replies.empty()) {
            return helper::encode(helper::Response{.result = helper::ResultCode::Ok, .status = {}});
        }
        auto reply = replies.front();
        replies.pop_front();
        return reply;
    }

    void reply(helper::ResultCode code, helper::MonitorStatus status = {}) {
        replies.emplace_back(helper::encode(helper::Response{.result = code, .status = status}));
    }

    [[nodiscard]] std::vector<helper::Command> commands() const {
        std::vector<helper::Command> seen;
        for (const helper::Request& request : requests) {
            seen.push_back(request.command);
        }
        return seen;
    }
};

/// The desktop: every Enable adds one monitor per device, named after the count so far.
class FakeModeApplier final : public DisplayModeApplier {
public:
    std::vector<VddTarget> monitors;
    std::vector<std::vector<std::wstring>> existing_seen;
    std::vector<VirtualMonitorConfig> applied;
    std::vector<DisplayLog> logs; // the log each apply was given
    std::optional<DisplayError> error;
    std::vector<ForeignDisplayMode> foreign;
    std::vector<ForeignDisplayMode> foreign_seen;
    std::vector<VddTarget> departing;
    std::vector<ForeignDisplayMode> restored;

    win::Expected<std::vector<VddTarget>, DisplayError> current_monitors() override {
        return monitors;
    }

    std::vector<ForeignDisplayMode> foreign_modes() override { return foreign; }

    void prepare_removal(std::span<const VddTarget> targets, const DisplayLog&) override {
        departing.assign(targets.begin(), targets.end());
    }

    void restore_modes(std::span<const ForeignDisplayMode> saved, const DisplayLog&) override {
        restored.assign(saved.begin(), saved.end());
    }

    win::Expected<std::vector<VddTarget>, DisplayError>
    apply(std::span<const VirtualMonitorConfig> configs, std::span<const VddTarget> existing,
          std::span<const ForeignDisplayMode> saved, const DisplayLog& log) override {
        auto& names_seen = existing_seen.emplace_back();
        for (const auto& target : existing) {
            names_seen.push_back(target.gdi_name);
        }
        applied.assign(configs.begin(), configs.end());
        logs.push_back(log);
        foreign_seen.assign(saved.begin(), saved.end());
        if (error) {
            return win::Expected<std::vector<VddTarget>, DisplayError>::failure(*error);
        }
        std::vector<VddTarget> targets;
        for (std::size_t i = 0; i < configs.size(); ++i) {
            const auto number = std::to_wstring(monitors.size() + 1);
            targets.push_back({.instance = L"ROOT\\DISPLAY\\000" + number,
                               .target_id = 256,
                               .gdi_name = L"DISPLAY" + number});
            monitors.push_back(targets.back());
        }
        return targets;
    }
};

struct Fixture {
    FakeChannel* channel = nullptr;
    FakeModeApplier* applier = nullptr;
    std::shared_ptr<VirtualDisplayHub> hub;

    Fixture() {
        auto owned_channel = std::make_unique<FakeChannel>();
        auto owned_applier = std::make_unique<FakeModeApplier>();
        channel = owned_channel.get();
        applier = owned_applier.get();
        hub =
            std::make_shared<VirtualDisplayHub>(std::move(owned_channel), std::move(owned_applier));
    }
};

VirtualMonitorConfig config(std::uint32_t width = 2560) {
    return {.width = width, .height = 1440, .refresh_millihertz = 60'000, .gpu_name = ""};
}

TEST(VirtualDisplayHub, KeepsForeignModesFromBeforeEnablingTheOsplayDevice) {
    Fixture f;
    f.applier->foreign = {{.instance = L"ROOT\\DISPLAY\\0002",
                           .target_id = 256,
                           .mode = {.width = 2560, .height = 1600, .refresh_hz = 120}}};
    const auto before = f.applier->foreign.front();
    f.channel->on_request = [&](const helper::Command command) {
        if (command == helper::Command::Enable) {
            f.applier->foreign.front().mode = {.width = 3456, .height = 2234, .refresh_hz = 120};
        }
    };

    const std::vector modes{config(3456)};
    ASSERT_TRUE(f.hub->create_monitors(&f, modes, {}));
    ASSERT_EQ(f.applier->foreign_seen.size(), 1U);
    EXPECT_EQ(f.applier->foreign_seen.front().instance, before.instance);
    EXPECT_EQ(f.applier->foreign_seen.front().target_id, before.target_id);
    EXPECT_EQ(f.applier->foreign_seen.front().mode, before.mode);
}

TEST(VirtualDisplayHub, CreateConfiguresThenEnablesItsDevicesOneByOne) {
    Fixture f;
    HubVirtualDisplays session(f.hub);

    const auto names = session.create_monitors(std::vector{config(), config(1920)});

    ASSERT_TRUE(names.has_value());
    EXPECT_EQ(names.value(), (std::vector<std::wstring>{L"DISPLAY1", L"DISPLAY2"}));
    ASSERT_EQ(f.channel->requests.size(), 3U);
    EXPECT_EQ(f.channel->requests[0].command, helper::Command::Configure);
    EXPECT_EQ(f.channel->requests[0].monitors, (std::vector{config(), config(1920)}));
    // One device per Enable request: devices enabled together share a driver process until
    // their next start, and the second monitor would then offer only the first one's modes (#30).
    EXPECT_EQ(f.channel->requests[1].command, helper::Command::Enable);
    EXPECT_EQ(f.channel->requests[1].devices, 0b01);
    EXPECT_EQ(f.channel->requests[2].command, helper::Command::Enable);
    EXPECT_EQ(f.channel->requests[2].devices, 0b10);
    EXPECT_EQ(f.applier->applied, (std::vector{config(), config(1920)}));
}

TEST(VirtualDisplayHub, RemembersItsOwnPositionBeforeDisableAndRestoresTheExistingDesktop) {
    Fixture f;
    HubVirtualDisplays first(f.hub);
    HubVirtualDisplays second(f.hub);
    ASSERT_TRUE(first.create_monitors(std::vector{config()}));
    ASSERT_TRUE(second.create_monitors(std::vector{config()}));
    f.applier->monitors.at(1).gdi_name = L"DISPLAY7";
    f.applier->foreign = {{.instance = L"physical", .target_id = 0, .mode = {}, .x = -2560}};
    f.channel->on_request = [&](const helper::Command command) {
        if (command == helper::Command::Disable) {
            ASSERT_EQ(f.applier->departing.size(), 1U);
            EXPECT_EQ(f.applier->departing.front().instance, L"ROOT\\DISPLAY\\0002");
            EXPECT_EQ(f.applier->departing.front().target_id, 256U);
            f.applier->foreign.front().x = 0;
        }
    };
    EXPECT_TRUE(second.remove_monitors());
    ASSERT_EQ(f.applier->restored.size(), 1U);
    EXPECT_EQ(f.applier->restored.front().x, -2560);
    f.channel->on_request = {};
}

TEST(VirtualDisplayHub, ASecondSessionGetsFreeDevicesAndLeavesTheFirstAlone) {
    Fixture f;
    HubVirtualDisplays first(f.hub);
    HubVirtualDisplays second(f.hub);
    ASSERT_TRUE(first.create_monitors(std::vector{config(), config()}).has_value());
    f.channel->requests.clear();

    const auto names = second.create_monitors(std::vector{config(1920)});

    ASSERT_TRUE(names.has_value());
    EXPECT_EQ(names.value(), std::vector<std::wstring>{L"DISPLAY3"});
    EXPECT_EQ(f.channel->commands(),
              (std::vector{helper::Command::Configure, helper::Command::Enable}))
        << "no Disable: the first session's monitors keep streaming";
    EXPECT_EQ(f.channel->requests[0].monitors, (std::vector{config(), config(), config(1920)}))
        << "every mode in use, for any device that starts";
    EXPECT_EQ(f.channel->requests[1].devices, 0b100);
    EXPECT_EQ(f.applier->existing_seen.back(),
              (std::vector<std::wstring>{L"DISPLAY1", L"DISPLAY2"}));
}

TEST(VirtualDisplayHub, ReplacingASessionsMonitorsTouchesOnlyItsDevices) {
    Fixture f;
    HubVirtualDisplays first(f.hub);
    HubVirtualDisplays second(f.hub);
    ASSERT_TRUE(first.create_monitors(std::vector{config(), config()}).has_value());
    ASSERT_TRUE(second.create_monitors(std::vector{config(1920)}).has_value());
    f.channel->requests.clear();

    ASSERT_TRUE(first.create_monitors(std::vector{config(1280)}).has_value());

    ASSERT_EQ(f.channel->requests.size(), 3U);
    EXPECT_EQ(f.channel->requests[0].command, helper::Command::Disable);
    EXPECT_EQ(f.channel->requests[0].devices, 0b011);
    EXPECT_EQ(f.channel->requests[1].monitors, (std::vector{config(1280), config(1920)}));
    EXPECT_EQ(f.channel->requests[2].command, helper::Command::Enable);
    EXPECT_EQ(f.channel->requests[2].devices, 0b001);
}

TEST(VirtualDisplayHub, RemovingFreesOnlyThatSessionsDevices) {
    Fixture f;
    HubVirtualDisplays first(f.hub);
    HubVirtualDisplays second(f.hub);
    ASSERT_TRUE(first.create_monitors(std::vector{config(), config()}).has_value());
    ASSERT_TRUE(second.create_monitors(std::vector{config()}).has_value());
    EXPECT_EQ(second.available_monitors(), 2U);
    f.channel->requests.clear();

    ASSERT_TRUE(first.remove_monitors().has_value());

    ASSERT_EQ(f.channel->requests.size(), 1U);
    EXPECT_EQ(f.channel->requests[0].command, helper::Command::Disable);
    EXPECT_EQ(f.channel->requests[0].devices, 0b011);
    EXPECT_EQ(second.available_monitors(), 4U);
    EXPECT_EQ(first.available_monitors(), 3U);
}

TEST(VirtualDisplayHub, NoMonitorIsLeftWhileOthersUseThemAll) {
    Fixture f;
    HubVirtualDisplays first(f.hub);
    HubVirtualDisplays second(f.hub);
    ASSERT_TRUE(first.create_monitors(std::vector(helper::kMaxMonitors, config())).has_value());
    f.channel->requests.clear();

    EXPECT_EQ(second.available_monitors(), 0U);
    const auto result = second.create_monitors(std::vector{config()});

    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), DisplayError::NoMonitorLeft);
    EXPECT_TRUE(f.channel->requests.empty());
}

TEST(VirtualDisplayHub, AClosingSessionRemovesItsMonitors) {
    Fixture f;
    {
        HubVirtualDisplays session(f.hub);
        ASSERT_TRUE(session.create_monitors(std::vector{config()}).has_value());
        f.channel->requests.clear();
    }
    ASSERT_EQ(f.channel->requests.size(), 1U);
    EXPECT_EQ(f.channel->requests[0].command, helper::Command::Disable);
    EXPECT_EQ(f.hub->free_monitors(), helper::kMaxMonitors);
}

TEST(VirtualDisplayHub, ModeFailureRemovesTheNewMonitorsOnly) {
    Fixture f;
    HubVirtualDisplays first(f.hub);
    HubVirtualDisplays second(f.hub);
    ASSERT_TRUE(first.create_monitors(std::vector{config()}).has_value());
    f.channel->requests.clear();
    f.applier->error = DisplayError::ModeChangeFailed;

    const auto result = second.create_monitors(std::vector{config()});

    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), DisplayError::ModeChangeFailed);
    ASSERT_EQ(f.channel->requests.size(), 3U);
    EXPECT_EQ(f.channel->requests[2].command, helper::Command::Disable);
    EXPECT_EQ(f.channel->requests[2].devices, 0b10);
    EXPECT_EQ(f.hub->free_monitors(), helper::kMaxMonitors - 1);
}

TEST(VirtualDisplayHub, TheModeSetupLogsToItsSession) {
    Fixture f;
    std::vector<std::string> heard;
    const DisplayLog log = [&](const osplay_log_level level, const std::string& message) {
        if (level == OSPLAY_LOG_WARNING) {
            heard.push_back(message);
        }
    };
    HubVirtualDisplays session(f.hub, log);

    ASSERT_TRUE(session.create_monitors(std::vector{config()}).has_value());
    ASSERT_EQ(f.applier->logs.size(), 1U);
    ASSERT_TRUE(f.applier->logs.back());
    f.applier->logs.back()(OSPLAY_LOG_WARNING, "Monitor DISPLAY1 shows 800x600.");
    f.applier->logs.back()(OSPLAY_LOG_INFO, "not a warning");

    EXPECT_EQ(heard, (std::vector<std::string>{"Monitor DISPLAY1 shows 800x600."}));
}

TEST(VirtualDisplayHub, ASessionsLogIsItsOwn) {
    // The hub is shared by every session of the process; what one's setup runs into is not
    // another's to hear.
    Fixture f;
    int heard = 0;
    const DisplayLog log = [&](const osplay_log_level, const std::string&) { ++heard; };
    HubVirtualDisplays logged(f.hub, log);
    HubVirtualDisplays silent(f.hub);

    ASSERT_TRUE(logged.create_monitors(std::vector{config()}).has_value());
    ASSERT_TRUE(silent.create_monitors(std::vector{config()}).has_value());

    ASSERT_EQ(f.applier->logs.size(), 2U);
    ASSERT_TRUE(f.applier->logs.front());
    EXPECT_FALSE(f.applier->logs.back());
    f.applier->logs.front()(OSPLAY_LOG_WARNING, "heard");
    EXPECT_EQ(heard, 1);
}

TEST(VirtualDisplayHub, EnableFailureSkipsTheModeChange) {
    Fixture f;
    HubVirtualDisplays session(f.hub);
    f.channel->reply(helper::ResultCode::Ok);
    f.channel->reply(helper::ResultCode::DeviceControlFailed);

    const auto result = session.create_monitors(std::vector{config()});

    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), DisplayError::DeviceControlFailed);
    EXPECT_TRUE(f.applier->applied.empty());
    EXPECT_EQ(f.hub->free_monitors(), helper::kMaxMonitors);
}

TEST(VirtualDisplayHub, InvalidConfigNeverReachesTheHelper) {
    Fixture f;
    HubVirtualDisplays session(f.hub);
    VirtualMonitorConfig bad = config();
    bad.refresh_millihertz = 1;

    const auto result = session.create_monitors(std::vector{bad});

    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), DisplayError::InvalidArgument);
    EXPECT_TRUE(f.channel->requests.empty());
}

TEST(VirtualDisplayHub, ConfigureFailureStopsBeforeEnable) {
    Fixture f;
    HubVirtualDisplays session(f.hub);
    f.channel->reply(helper::ResultCode::ConfigWriteFailed);

    const auto result = session.create_monitors(std::vector{config()});

    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), DisplayError::ConfigWriteFailed);
    EXPECT_EQ(f.channel->requests.size(), 1U);
    EXPECT_EQ(f.hub->free_monitors(), helper::kMaxMonitors);
}

TEST(VirtualDisplayHub, MapsHelperResultCodes) {
    EXPECT_EQ(osplay::engine::to_display_error(helper::ResultCode::VddNotInstalled),
              DisplayError::VddNotInstalled);
    EXPECT_EQ(osplay::engine::to_display_error(helper::ResultCode::DeviceControlFailed),
              DisplayError::DeviceControlFailed);
    EXPECT_EQ(osplay::engine::to_display_error(helper::ResultCode::UnsupportedVersion),
              DisplayError::ProtocolMismatch);
    EXPECT_EQ(osplay::engine::to_display_error(helper::ResultCode::ValueOutOfRange),
              DisplayError::InvalidArgument);
    EXPECT_EQ(osplay::engine::to_display_error(helper::ResultCode::NotConfigured),
              DisplayError::Rejected);
}

TEST(VirtualDisplayHub, TransportErrorsPassThrough) {
    Fixture f;
    HubVirtualDisplays session(f.hub);
    ASSERT_TRUE(session.create_monitors(std::vector{config()}).has_value());
    f.channel->replies.emplace_back(
        win::Expected<helper::Bytes, DisplayError>::failure(DisplayError::ConnectionLost));

    const auto result = session.remove_monitors();

    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), DisplayError::ConnectionLost);
}

TEST(VirtualDisplayHub, GarbledResponsesAreProtocolMismatches) {
    Fixture f;
    HubVirtualDisplays session(f.hub);
    f.channel->replies.emplace_back(helper::Bytes{0x01, 0x02, 0x03});

    const auto result = session.status();

    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), DisplayError::ProtocolMismatch);
}

TEST(VirtualDisplayHub, StatusReturnsHelperState) {
    Fixture f;
    HubVirtualDisplays session(f.hub);
    const helper::MonitorStatus state{.vdd_installed = true,
                                      .enabled_devices = 0b1,
                                      .configured = true,
                                      .width = 2560,
                                      .height = 1664,
                                      .refresh_millihertz = 60'000};
    f.channel->reply(helper::ResultCode::Ok, state);

    const auto result = session.status();

    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result.value(), state);
}

} // namespace

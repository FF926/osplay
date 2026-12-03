#include <osplay/win/helper_request_handler.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace osplay::win::helper; // NOLINT(google-build-using-namespace)

/// The driver's devices as Windows lists them. Other programs install devices with the same
/// driver, under the same hardware ID: a device is Osplay's only with Osplay's owner mark, and one
/// without the mark is never touched, whatever made it (another program, or an earlier Osplay,
/// which wrote no marks).
class FakeDevices final : public VirtualMonitorDevices {
public:
    struct Device {
        bool mine = true; // carries Osplay's owner mark
        bool on = false;
    };
    static Device owned(bool on) { return Device{.mine = true, .on = on}; }
    static Device unmarked(bool on) { return Device{.mine = false, .on = on}; }

    /// One switched-off device of Osplay's, as the installer leaves it.
    std::vector<Device> devices{owned(false)};
    bool fail_changes = false;
    bool fail_add = false;
    bool added_devices_appear = true;
    int added = 0;
    /// Every switch, as (position in `devices`, switched on?).
    std::vector<std::pair<std::size_t, bool>> changes;

    /// Positions of Osplay's devices in Windows' order: device number i of the protocol is the
    /// i-th.
    std::vector<std::size_t> owned_positions() const {
        std::vector<std::size_t> positions;
        for (std::size_t position = 0; position < devices.size(); ++position) {
            if (devices.at(position).mine) {
                positions.push_back(position);
            }
        }
        return positions;
    }
    /// Whether every device is switched on, in Windows' order.
    std::vector<bool> on() const {
        std::vector<bool> states;
        for (const Device& device : devices) {
            states.push_back(device.on);
        }
        return states;
    }

    bool is_installed() override { return !owned_positions().empty(); }
    std::size_t count() override { return owned_positions().size(); }
    bool add() override {
        if (fail_add) {
            return false;
        }
        if (added_devices_appear) {
            devices.push_back(owned(true));
        }
        ++added;
        return true;
    }
    bool is_enabled(std::size_t index) override {
        return devices.at(owned_positions().at(index)).on;
    }
    bool set_enabled(std::size_t index, bool value) override {
        if (fail_changes) {
            return false;
        }
        const std::size_t position = owned_positions().at(index);
        changes.emplace_back(position, value);
        devices.at(position).on = value;
        return true;
    }
    std::vector<std::string> others() override {
        std::vector<std::string> ids;
        for (std::size_t position = 0; position < devices.size(); ++position) {
            if (!devices.at(position).mine) {
                ids.push_back("ROOT\\DISPLAY\\" + std::to_string(position));
            }
        }
        return ids;
    }
};

class FakeSettings final : public SettingsStore {
public:
    bool fail = false;
    /// What the file holds; other programs' devices read it too.
    std::string existing;
    std::vector<std::string> written;

    std::string read() override { return existing; }
    bool write(const std::string& contents) override {
        if (fail) {
            return false;
        }
        written.push_back(contents);
        existing = contents;
        return true;
    }
};

class FakeLog final : public HelperLog {
public:
    std::vector<std::string> infos;
    std::vector<std::string> warnings;
    std::vector<std::string> errors;

    void info(std::string_view message) override { infos.emplace_back(message); }
    void warning(std::string_view message) override { warnings.emplace_back(message); }
    void error(std::string_view message) override { errors.emplace_back(message); }

    bool says(const std::string& text) const {
        for (const std::string& line : infos) {
            if (line.find(text) != std::string::npos) {
                return true;
            }
        }
        return false;
    }
};

class RequestHandlerTest : public ::testing::Test {
protected:
    FakeDevices devices;
    FakeSettings settings;
    FakeLog log;
    RequestHandler handler{devices, settings, log};

    static Request configure_request(std::size_t monitors = 1) {
        return Request{
            .command = Command::Configure,
            .monitors = std::vector<MonitorConfig>(
                monitors,
                {.width = 2560, .height = 1664, .refresh_millihertz = 60'000, .gpu_name = ""}),
        };
    }
    static Request simple(Command command) { return Request{.command = command, .monitors = {}}; }
    static Request enable(std::uint8_t devices) {
        return Request{.command = Command::Enable, .monitors = {}, .devices = devices};
    }
    static Request disable(std::uint8_t devices) {
        return Request{.command = Command::Disable, .monitors = {}, .devices = devices};
    }
};

TEST_F(RequestHandlerTest, ConfigureWritesSettingsAndEnableAddsMonitor) {
    EXPECT_EQ(handler.handle(configure_request()).result, ResultCode::Ok);
    ASSERT_EQ(settings.written.size(), 1U);
    EXPECT_NE(settings.written[0].find("<width>2560</width>"), std::string::npos);

    EXPECT_EQ(handler.handle(enable(0b1)).result, ResultCode::Ok);
    EXPECT_EQ(devices.on(), (std::vector<bool>{true}));
}

TEST_F(RequestHandlerTest, EnableWithoutConfigurationIsRefused) {
    EXPECT_EQ(handler.handle(enable(0b1)).result, ResultCode::NotConfigured);
    EXPECT_EQ(devices.on(), (std::vector<bool>{false}));
}

TEST_F(RequestHandlerTest, MissingDriverIsReported) {
    devices.devices.clear();
    EXPECT_EQ(handler.handle(configure_request()).result, ResultCode::Ok);
    EXPECT_EQ(handler.handle(disable(0b1)).result, ResultCode::VddNotInstalled);
    EXPECT_FALSE(handler.handle(simple(Command::Status)).status.vdd_installed);
}

// (fork) A cleanup that removed every node heals on the next connection: enable() installs a
// fresh one from the driver package in the store instead of answering "driver not installed".
TEST_F(RequestHandlerTest, EnableAddsANodeBackWhenEveryNodeIsGone) {
    devices.devices.clear();
    EXPECT_EQ(handler.handle(configure_request()).result, ResultCode::Ok);
    EXPECT_EQ(handler.handle(enable(0b1)).result, ResultCode::Ok);
    EXPECT_EQ(devices.added, 1);
    EXPECT_EQ(devices.on(), (std::vector<bool>{true}));
}

TEST_F(RequestHandlerTest, MissingDriverIsFinalOnlyWhenAddingFails) {
    devices.devices.clear();
    devices.fail_add = true;
    EXPECT_EQ(handler.handle(configure_request()).result, ResultCode::Ok);
    EXPECT_EQ(handler.handle(enable(0b1)).result, ResultCode::VddNotInstalled);
}

// (fork) Another program's device with the same driver is not taken over: Osplay has none here,
// so it adds one of its own and leaves the other switched off.
TEST_F(RequestHandlerTest, EnableAddsADeviceOfOsplayOwnBesideAnotherPrograms) {
    devices.devices = {FakeDevices::unmarked(false)};
    ASSERT_EQ(handler.handle(configure_request()).result, ResultCode::Ok);

    EXPECT_EQ(handler.handle(enable(0b1)).result, ResultCode::Ok);
    EXPECT_EQ(devices.added, 1);
    EXPECT_EQ(devices.on(), (std::vector<bool>{false, true}));
    EXPECT_EQ(handler.handle(simple(Command::Status)).status.enabled_devices, 0b1);
}

// (fork) A device from an earlier Osplay carries no mark, so it cannot be told from another
// program's: it keeps its monitor, and Osplay never puts one of its own on it.
TEST_F(RequestHandlerTest, ADeviceWithoutTheMarkIsNeverUsedOrTouched) {
    devices.devices = {FakeDevices::unmarked(true)};
    ASSERT_EQ(handler.handle(configure_request()).result, ResultCode::Ok);

    EXPECT_EQ(handler.handle(enable(0b1)).result, ResultCode::Ok);
    EXPECT_EQ(devices.added, 1);
    EXPECT_EQ(devices.on(), (std::vector<bool>{true, true}));

    EXPECT_EQ(handler.handle(disable(kAllDevices)).result, ResultCode::Ok);
    EXPECT_EQ(devices.on(), (std::vector<bool>{true, false}))
        << "the device without the mark keeps its monitor";
    EXPECT_EQ(handler.handle(simple(Command::Status)).status.enabled_devices, 0);
}

// (fork) Device numbers count Osplay's devices only. Windows hands out instance numbers, so
// another program's devices come before, between and after Osplay's.
TEST_F(RequestHandlerTest, DeviceNumbersCountOnlyOsplayDevicesWhateverTheirOrder) {
    devices.devices = {FakeDevices::unmarked(false), FakeDevices::owned(false),
                       FakeDevices::unmarked(true), FakeDevices::owned(false)};
    ASSERT_EQ(handler.handle(configure_request(2)).result, ResultCode::Ok);

    EXPECT_EQ(handler.handle(enable(0b11)).result, ResultCode::Ok);
    EXPECT_EQ(devices.on(), (std::vector<bool>{false, true, true, true}))
        << "the other program's keep their state";
    EXPECT_EQ(handler.handle(simple(Command::Status)).status.enabled_devices, 0b11);

    EXPECT_EQ(handler.handle(disable(0b10)).result, ResultCode::Ok);
    EXPECT_EQ(devices.on(), (std::vector<bool>{false, true, true, false}));
    EXPECT_EQ(devices.changes,
              (std::vector<std::pair<std::size_t, bool>>{{1, true}, {3, true}, {3, false}}));
}

// (fork) A device of another program that appears with a lower instance number moves nothing.
TEST_F(RequestHandlerTest, DeviceNumbersStayWithTheirDevicesWhenAnotherProgramAddsOne) {
    ASSERT_EQ(handler.handle(configure_request()).result, ResultCode::Ok);
    ASSERT_EQ(handler.handle(enable(0b1)).result, ResultCode::Ok);
    ASSERT_EQ(devices.on(), (std::vector<bool>{true}));

    devices.devices.insert(devices.devices.begin(), FakeDevices::unmarked(true));
    EXPECT_EQ(handler.handle(simple(Command::Status)).status.enabled_devices, 0b1);

    EXPECT_EQ(handler.handle(disable(0b1)).result, ResultCode::Ok);
    EXPECT_EQ(devices.on(), (std::vector<bool>{true, false}));
    EXPECT_EQ(devices.changes, (std::vector<std::pair<std::size_t, bool>>{{0, true}, {1, false}}));
}

TEST_F(RequestHandlerTest, ConfiguringLeavesRunningMonitorsAlone) {
    ASSERT_EQ(handler.handle(configure_request()).result, ResultCode::Ok);
    ASSERT_EQ(handler.handle(enable(0b1)).result, ResultCode::Ok);
    devices.changes.clear();

    EXPECT_EQ(handler.handle(configure_request(2)).result, ResultCode::Ok);
    EXPECT_TRUE(devices.changes.empty()) << "another session's monitor keeps streaming";
    EXPECT_EQ(settings.written.size(), 2U);
}

// (fork) Other programs' devices read the same settings file when they start, so the modes they
// need stay in it through every Configure, and Osplay's own earlier modes go.
TEST_F(RequestHandlerTest, ConfigureKeepsAnotherProgramsModesInTheSharedSettings) {
    settings.existing = "<vdd_settings>\n    <resolutions>\n"
                        "        <resolution><width>2560</width><height>1600</height>"
                        "<refresh_rate>120</refresh_rate></resolution>\n"
                        "    </resolutions>\n</vdd_settings>\n";

    ASSERT_EQ(handler.handle(configure_request()).result, ResultCode::Ok);
    ASSERT_EQ(settings.written.size(), 1U);
    EXPECT_NE(settings.written[0].find("<height>1664</height>"), std::string::npos)
        << "Osplay's mode";
    EXPECT_NE(settings.written[0].find("<height>1600</height>"), std::string::npos)
        << "the other program's mode";
    EXPECT_NE(settings.written[0].find("<refresh_rate>120</refresh_rate>"), std::string::npos);

    ASSERT_EQ(handler.handle(configure_request(2)).result, ResultCode::Ok);
    ASSERT_EQ(settings.written.size(), 2U);
    EXPECT_NE(settings.written[1].find("<refresh_rate>120</refresh_rate>"), std::string::npos)
        << "still there on a reconnect";
}

TEST_F(RequestHandlerTest, EnableAddsTheNamedDevicesThatAreMissing) {
    ASSERT_EQ(handler.handle(configure_request(3)).result, ResultCode::Ok);
    EXPECT_EQ(handler.handle(enable(0b111)).result, ResultCode::Ok);
    EXPECT_EQ(devices.added, 2);
    EXPECT_EQ(devices.on(), (std::vector<bool>{true, true, true}));
    EXPECT_EQ(handler.handle(simple(Command::Status)).status.enabled_devices, 0b111);
}

TEST_F(RequestHandlerTest, EnableTouchesOnlyTheNamedDevices) {
    devices.devices = {FakeDevices::owned(true), FakeDevices::owned(false),
                       FakeDevices::owned(false)};
    ASSERT_EQ(handler.handle(configure_request(2)).result, ResultCode::Ok);
    EXPECT_EQ(handler.handle(enable(0b100)).result, ResultCode::Ok);
    EXPECT_EQ(devices.added, 0);
    EXPECT_EQ(devices.on(), (std::vector<bool>{true, false, true}));
    EXPECT_EQ(devices.changes, (std::vector<std::pair<std::size_t, bool>>{{2, true}}));
}

TEST_F(RequestHandlerTest, DisableTouchesOnlyTheNamedDevices) {
    devices.devices = {FakeDevices::owned(true), FakeDevices::owned(true),
                       FakeDevices::owned(true)};
    EXPECT_EQ(handler.handle(disable(0b101)).result, ResultCode::Ok);
    EXPECT_EQ(devices.on(), (std::vector<bool>{false, true, false}));
}

TEST_F(RequestHandlerTest, DisableRemovesMonitor) {
    ASSERT_EQ(handler.handle(configure_request()).result, ResultCode::Ok);
    ASSERT_EQ(handler.handle(enable(0b1)).result, ResultCode::Ok);

    EXPECT_EQ(handler.handle(disable(0b1)).result, ResultCode::Ok);
    EXPECT_EQ(devices.on(), (std::vector<bool>{false}));
    EXPECT_EQ(handler.handle(simple(Command::Status)).status.enabled_devices, 0);
}

TEST_F(RequestHandlerTest, DisableWithoutMonitorChangesNothingAndLogsNothing) {
    EXPECT_EQ(handler.handle(disable(kAllDevices)).result, ResultCode::Ok);
    EXPECT_TRUE(devices.changes.empty());
    EXPECT_TRUE(log.infos.empty());
}

TEST_F(RequestHandlerTest, ResetRemovesMonitorAndForgetsConfiguration) {
    ASSERT_EQ(handler.handle(configure_request()).result, ResultCode::Ok);
    ASSERT_EQ(handler.handle(enable(0b1)).result, ResultCode::Ok);

    handler.reset();

    EXPECT_EQ(devices.on(), (std::vector<bool>{false}));
    EXPECT_FALSE(handler.handle(simple(Command::Status)).status.configured);
    EXPECT_EQ(handler.handle(enable(0b1)).result, ResultCode::NotConfigured);
}

TEST_F(RequestHandlerTest, ResetDisablesOsplayMonitorsLeftEnabledBeforeTheServiceStarted) {
    devices.devices = {FakeDevices::owned(true), FakeDevices::owned(false),
                       FakeDevices::owned(true), FakeDevices::owned(false),
                       FakeDevices::owned(true)};
    handler.reset();
    EXPECT_EQ(devices.on(), (std::vector<bool>{false, false, false, false, false}))
        << "also devices beyond the four Osplay uses";
}

// (fork) Another program's monitor, on for its own viewer, outlives every cleanup of Osplay's:
// the service starting, stopping, the client leaving or a crashed session.
TEST_F(RequestHandlerTest, ResetLeavesAnotherProgramsMonitorsAlone) {
    devices.devices = {FakeDevices::owned(true), FakeDevices::unmarked(true),
                       FakeDevices::owned(false), FakeDevices::unmarked(false)};
    handler.reset();
    EXPECT_EQ(devices.on(), (std::vector<bool>{false, true, false, false}));
    EXPECT_EQ(devices.changes, (std::vector<std::pair<std::size_t, bool>>{{0, false}}));
    EXPECT_TRUE(log.says("Left alone, not Osplay's: ROOT\\DISPLAY\\1, ROOT\\DISPLAY\\3"));
    EXPECT_TRUE(log.says("Virtual monitors removed (reset): 1"));
}

// (fork) The service goes away with Osplay's monitors on (a crash, a power cut). The next one
// finds the devices by their owner mark, which is not memory, and sweeps exactly those.
TEST_F(RequestHandlerTest, TheNextServiceSweepsTheMonitorsOsplayLeftBehindAndNoOthers) {
    devices.devices = {FakeDevices::unmarked(true), FakeDevices::owned(false),
                       FakeDevices::owned(false)};
    RequestHandler before(devices, settings, log); // goes away without a reset
    ASSERT_EQ(before.handle(configure_request(2)).result, ResultCode::Ok);
    ASSERT_EQ(before.handle(enable(0b11)).result, ResultCode::Ok);
    ASSERT_EQ(devices.on(), (std::vector<bool>{true, true, true}));

    RequestHandler restarted(devices, settings, log);
    restarted.reset();

    EXPECT_EQ(devices.on(), (std::vector<bool>{true, false, false}));
    EXPECT_TRUE(log.says("Virtual monitors removed (reset): 2"));
}

TEST_F(RequestHandlerTest, AddedDevicesThatDoNotAppearAreNotAddedAgain) {
    devices.added_devices_appear = false;
    ASSERT_EQ(handler.handle(configure_request(3)).result, ResultCode::Ok);
    EXPECT_EQ(handler.handle(enable(0b111)).result, ResultCode::DeviceControlFailed);
    EXPECT_EQ(devices.added, 2);
}

TEST_F(RequestHandlerTest, ADeviceThatCannotBeAddedIsReported) {
    devices.fail_add = true;
    ASSERT_EQ(handler.handle(configure_request(2)).result, ResultCode::Ok);
    EXPECT_EQ(handler.handle(enable(0b11)).result, ResultCode::DeviceControlFailed);
    EXPECT_EQ(log.errors.size(), 1U);
}

TEST_F(RequestHandlerTest, StatusReportsConfiguration) {
    ASSERT_EQ(handler.handle(configure_request()).result, ResultCode::Ok);
    const Response response = handler.handle(simple(Command::Status));

    EXPECT_TRUE(response.status.vdd_installed);
    EXPECT_EQ(response.status.enabled_devices, 0);
    EXPECT_TRUE(response.status.configured);
    EXPECT_EQ(response.status.width, 2560U);
    EXPECT_EQ(response.status.height, 1664U);
    EXPECT_EQ(response.status.refresh_millihertz, 60'000U);
}

TEST_F(RequestHandlerTest, FailuresAreReportedAndLogged) {
    settings.fail = true;
    EXPECT_EQ(handler.handle(configure_request()).result, ResultCode::ConfigWriteFailed);

    settings.fail = false;
    ASSERT_EQ(handler.handle(configure_request()).result, ResultCode::Ok);
    devices.fail_changes = true;
    EXPECT_EQ(handler.handle(enable(0b1)).result, ResultCode::DeviceControlFailed);
    EXPECT_EQ(log.errors.size(), 2U);
}

TEST_F(RequestHandlerTest, DeviceMasksOutOfRangeAreRejected) {
    ASSERT_EQ(handler.handle(configure_request()).result, ResultCode::Ok);
    EXPECT_EQ(handler.handle(enable(0)).result, ResultCode::ValueOutOfRange);
    EXPECT_EQ(handler.handle(disable(kAllDevices + 1)).result, ResultCode::ValueOutOfRange);
    EXPECT_TRUE(devices.changes.empty());
}

TEST_F(RequestHandlerTest, MalformedMessagesAreRejectedAndLogged) {
    Bytes message = encode(configure_request());
    // After the header: count, reserved, GPU name length 0, then the first monitor's width.
    message[16] = 0x01; // width becomes 1
    message[17] = 0x00;
    message[18] = 0x00;
    message[19] = 0x00;

    const auto response = decode_response(handler.handle(message));

    ASSERT_TRUE(response.has_value());
    EXPECT_EQ(response.value().result, ResultCode::ValueOutOfRange);
    EXPECT_TRUE(settings.written.empty());
    ASSERT_EQ(log.warnings.size(), 1U);
    EXPECT_NE(log.warnings[0].find("value out of range"), std::string::npos);
}

TEST_F(RequestHandlerTest, OutOfRangeInProcessRequestsAreRejected) {
    Request request = configure_request();
    request.monitors.front().width = 100;
    EXPECT_EQ(handler.handle(request).result, ResultCode::ValueOutOfRange);
    EXPECT_TRUE(settings.written.empty());
}

} // namespace

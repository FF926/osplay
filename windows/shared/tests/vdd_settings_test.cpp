#include <osplay/win/vdd_settings.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <string>
#include <string_view>

namespace {

using osplay::win::kMaxVddSettingsBytes;
using osplay::win::kOwnModesBegin;
using osplay::win::kOwnModesEnd;
using osplay::win::render_vdd_settings;
using osplay::win::helper::MonitorConfig;

std::size_t count_of(const std::string& haystack, const std::string& needle) {
    std::size_t count = 0;
    for (auto at = haystack.find(needle); at != std::string::npos;
         at = haystack.find(needle, at + 1)) {
        ++count;
    }
    return count;
}

// const, not constexpr: MSVC rejects a constant MonitorConfig, whose gpu_name is a std::string.
const MonitorConfig kMac{
    .width = 3456, .height = 2234, .refresh_millihertz = 60'000, .gpu_name = ""};

TEST(VddSettings, DescribesExactlyOneMonitorWithOneMode) {
    const std::string xml = render_vdd_settings(
        {{.width = 2560, .height = 1664, .refresh_millihertz = 60'000, .gpu_name = ""}});

    EXPECT_NE(xml.find("<count>1</count>"), std::string::npos);
    EXPECT_EQ(count_of(xml, "<resolution>"), 1U);
    EXPECT_NE(xml.find("<width>2560</width>"), std::string::npos);
    EXPECT_NE(xml.find("<height>1664</height>"), std::string::npos);
    EXPECT_NE(xml.find("<refresh_rate>60</refresh_rate>"), std::string::npos);
    // Global refresh rates would multiply the mode list.
    EXPECT_EQ(xml.find("<g_refresh_rate>"), std::string::npos);
}

TEST(VddSettings, EmptyGpuNameLetsTheDriverChoose) {
    const std::string xml = render_vdd_settings(
        {{.width = 1920, .height = 1080, .refresh_millihertz = 60'000, .gpu_name = ""}});
    EXPECT_NE(xml.find("<friendlyname>default</friendlyname>"), std::string::npos);
}

TEST(VddSettings, EscapesGpuName) {
    const std::string xml = render_vdd_settings({{.width = 1920,
                                                  .height = 1080,
                                                  .refresh_millihertz = 60'000,
                                                  .gpu_name = "A&B <x> \"q\" 'y'"}});
    EXPECT_NE(
        xml.find("<friendlyname>A&amp;B &lt;x&gt; &quot;q&quot; &apos;y&apos;</friendlyname>"),
        std::string::npos);
}

TEST(VddSettings, FormatsFractionalRefreshRates) {
    const auto refresh = [](std::uint32_t millihertz) {
        return render_vdd_settings(
            {{.width = 1920, .height = 1080, .refresh_millihertz = millihertz, .gpu_name = ""}});
    };
    EXPECT_NE(refresh(59'940).find("<refresh_rate>59.94</refresh_rate>"), std::string::npos);
    EXPECT_NE(refresh(144'000).find("<refresh_rate>144</refresh_rate>"), std::string::npos);
    EXPECT_NE(refresh(23'976).find("<refresh_rate>23.976</refresh_rate>"), std::string::npos);
    EXPECT_NE(refresh(60'001).find("<refresh_rate>60.001</refresh_rate>"), std::string::npos);
}

TEST(VddSettings, GivesEachDeviceOneMonitorThatOffersEveryDistinctModeOnce) {
    const osplay::win::helper::MonitorConfig large{
        .width = 2560, .height = 1440, .refresh_millihertz = 60'000, .gpu_name = ""};
    const osplay::win::helper::MonitorConfig small{
        .width = 1920, .height = 1080, .refresh_millihertz = 60'000, .gpu_name = ""};
    const std::string xml = render_vdd_settings({large, small, large});
    // Every monitor has its own device; two on one device stall the desktop.
    EXPECT_NE(xml.find("<count>1</count>"), std::string::npos);
    EXPECT_EQ(count_of(xml, "<resolution>"), 2U);
    EXPECT_LT(xml.find("<width>2560</width>"), xml.find("<width>1920</width>"))
        << "the first monitor's mode is the preferred one";
}

TEST(VddSettings, KeepsHardwareCursorOutOfFrames) {
    const std::string xml = render_vdd_settings(
        {{.width = 1920, .height = 1080, .refresh_millihertz = 60'000, .gpu_name = ""}});
    EXPECT_NE(xml.find("<HardwareCursor>true</HardwareCursor>"), std::string::npos);
}

// (fork) Another program installs devices with the same driver, and they read this file too. Its
// own settings file, with the modes of the tablet it serves and rates for every resolution.
constexpr std::string_view kOtherProgramsFile = R"(<?xml version='1.0' encoding='utf-8'?>
<vdd_settings>
    <monitors>
        <count>1</count>
    </monitors>
    <gpu>
        <friendlyname>default</friendlyname>
    </gpu>
	<global>
		<!--These are global refreshrates, any you add in here, will be replicated to all resolutions-->
		<g_refresh_rate>60</g_refresh_rate>
		<g_refresh_rate>120</g_refresh_rate>
	</global>
    <resolutions>
        <resolution>
            <width>800</width>
            <height>600</height>
            <refresh_rate>30</refresh_rate>
        </resolution>
        <resolution>
            <width>2560</width>
            <height>1600</height>
            <refresh_rate>30</refresh_rate>
        </resolution>
    </resolutions>
    <options>
		<HardwareCursor>true</HardwareCursor>
	</options>
</vdd_settings>
)";

TEST(VddSettings, KeepsAnotherProgramsModesAndGlobalRates) {
    const std::string xml = render_vdd_settings({kMac}, std::string(kOtherProgramsFile));

    EXPECT_EQ(count_of(xml, "<resolution>"), 3U);
    EXPECT_NE(xml.find("<width>800</width>"), std::string::npos);
    EXPECT_NE(xml.find("<width>2560</width>\n            <height>1600</height>"), std::string::npos)
        << "the other program's mode";
    EXPECT_EQ(count_of(xml, "<g_refresh_rate>"), 2U);
    EXPECT_LT(xml.find("<height>600</height>"), xml.find("<height>1600</height>"));
    EXPECT_LT(xml.find("<height>1600</height>"), xml.find("<height>2234</height>"))
        << "the other program's preferred mode stays first";
}

TEST(VddSettings, ItsOwnModesLieBetweenTheTwoMarks) {
    const std::string xml = render_vdd_settings({kMac}, std::string(kOtherProgramsFile));

    const auto begin = xml.find(kOwnModesBegin);
    const auto end = xml.find(kOwnModesEnd);
    ASSERT_NE(begin, std::string::npos);
    ASSERT_NE(end, std::string::npos);
    EXPECT_LT(begin, xml.find("<height>2234</height>"));
    EXPECT_LT(xml.find("<height>2234</height>"), end);
    EXPECT_LT(xml.find("<height>600</height>"), begin);
    EXPECT_LT(xml.find("<height>1600</height>"), begin);
}

TEST(VddSettings, TheNextSessionReplacesOnlyOsplayModes) {
    const std::string first = render_vdd_settings({kMac}, std::string(kOtherProgramsFile));

    const MonitorConfig tablet{
        .width = 2560, .height = 1664, .refresh_millihertz = 120'000, .gpu_name = ""};
    const std::string second = render_vdd_settings({tablet}, first);

    EXPECT_EQ(second.find("<height>2234</height>"), std::string::npos) << "last session's mode";
    EXPECT_NE(second.find("<height>1664</height>"), std::string::npos);
    EXPECT_NE(second.find("<refresh_rate>120</refresh_rate>"), std::string::npos);
    EXPECT_EQ(count_of(second, "<resolution>"), 3U);
    EXPECT_NE(second.find("<height>600</height>"), std::string::npos)
        << "the other program's modes stay";
    EXPECT_NE(second.find("<height>1600</height>"), std::string::npos);
    EXPECT_EQ(count_of(second, "<g_refresh_rate>"), 2U);
}

TEST(VddSettings, ForeignModesAfterOsplayBlockBecomePreferredOnTheNextSession) {
    // Older Osplay builds wrote their own modes first. EzDisplay also appends tablet modes.
    const std::string first = render_vdd_settings({kMac});
    const std::string added = "<resolution><width>2560</width><height>1600</height>"
                              "<refresh_rate>120</refresh_rate></resolution>\n    ";
    const std::size_t end = first.find("    </resolutions>");
    const std::string shared = first.substr(0, end) + added + first.substr(end + 4);
    ASSERT_EQ(count_of(shared, "<resolution>"), 2U);

    const std::string next = render_vdd_settings({kMac}, shared);

    EXPECT_EQ(count_of(next, "<resolution>"), 2U);
    EXPECT_LT(next.find("<height>1600</height>"), next.find(kOwnModesBegin));
    EXPECT_LT(next.find("<height>1600</height>"), next.find("<height>2234</height>"));
}

TEST(VddSettings, KeepsTheModesOfAFileFromAnEarlierOsplay) {
    // Before the marks existed: Osplay's file with a mode another program appended to it. Which
    // are whose cannot be told, so all of them stay, each once.
    const std::string legacy = R"(<?xml version="1.0" encoding="utf-8"?>
<!-- Generated by Osplay. Rewritten before every session; manual edits are lost. -->
<vdd_settings>
    <monitors>
        <count>1</count>
    </monitors>
    <gpu>
        <friendlyname>default</friendlyname>
    </gpu>
    <global>
    </global>
    <resolutions>
        <resolution>
            <width>3456</width>
            <height>2234</height>
            <refresh_rate>60</refresh_rate>
        </resolution>
    <resolution><width>2560</width><height>1600</height><refresh_rate>60</refresh_rate></resolution><resolution><width>2560</width><height>1600</height><refresh_rate>120</refresh_rate></resolution></resolutions>
    <logging>
        <logging>false</logging>
    </logging>
</vdd_settings>
)";

    const std::string xml = render_vdd_settings({kMac}, legacy);

    EXPECT_EQ(count_of(xml, "<resolution>"), 3U);
    EXPECT_EQ(count_of(xml, "<height>2234</height>"), 1U) << "listed by both, kept once";
    EXPECT_NE(xml.find("<refresh_rate>60</refresh_rate>\n        </resolution>\n        "
                       "<resolution>\n            <width>2560</width>\n"
                       "            <height>1600</height>"),
              std::string::npos)
        << "the other program's modes, in file order";
    EXPECT_NE(xml.find("<refresh_rate>120</refresh_rate>"), std::string::npos);
}

TEST(VddSettings, ReadsRatesTheWayTheDriverDoes) {
    const std::string file = "\xEF\xBB\xBF<?xml version='1.0'?>\n"
                             "<vdd_settings><resolutions>\n"
                             "<resolution>\n <width>1920</width>\n <height>1080</height>\n"
                             " <refresh_rate> 59.94 </refresh_rate>\n</resolution>\n"
                             "<resolution><width>2388</width><height>1668</height>"
                             "<refresh_rate>120.0</refresh_rate></resolution>\n"
                             "</resolutions></vdd_settings>";

    const std::string xml = render_vdd_settings({kMac}, file);

    EXPECT_NE(xml.find("<refresh_rate>59.94</refresh_rate>"), std::string::npos);
    EXPECT_NE(xml.find("<height>1668</height>"), std::string::npos);
    EXPECT_NE(xml.find("<refresh_rate>120</refresh_rate>"), std::string::npos);
}

TEST(VddSettings, AnotherProgramsModeIsListedOnce) {
    // Listed twice over, and once in the very mode Osplay asks for.
    const std::string file =
        "<vdd_settings><resolutions>"
        "<resolution><width>2560</width><height>1600</height>"
        "<refresh_rate>120</refresh_rate></resolution>"
        "<resolution><width>2560</width><height>1600</height>"
        "<refresh_rate>120</refresh_rate></resolution>"
        "<resolution><width>3456</width><height>2234</height>"
        "<refresh_rate>60</refresh_rate></resolution>"
        "</resolutions><global>"
        "<g_refresh_rate>60</g_refresh_rate><g_refresh_rate>60</g_refresh_rate>"
        "<g_refresh_rate>0</g_refresh_rate></global></vdd_settings>";

    const std::string xml = render_vdd_settings({kMac}, file);

    EXPECT_EQ(count_of(xml, "<resolution>"), 2U);
    EXPECT_EQ(count_of(xml, "<height>2234</height>"), 1U);
    EXPECT_EQ(count_of(xml, "<g_refresh_rate>"), 1U);

    const MonitorConfig next_monitor{
        .width = 1920, .height = 1080, .refresh_millihertz = 60'000, .gpu_name = ""};
    const std::string next = render_vdd_settings({next_monitor}, xml);
    EXPECT_EQ(count_of(next, "<height>2234</height>"), 1U)
        << "the shared mode stays available when Osplay no longer requests it";
    EXPECT_LT(next.find("<height>2234</height>"), next.find(kOwnModesBegin));
}

TEST(VddSettings, AFileItCannotMakeSenseOfIsReplacedWhole) {
    const MonitorConfig tablet{
        .width = 2560, .height = 1664, .refresh_millihertz = 60'000, .gpu_name = ""};
    const std::string plain = render_vdd_settings({tablet});
    const std::string oversized(kMaxVddSettingsBytes + 1, 'x');
    // An unterminated comment: nothing after it is anything the driver could have read.
    const std::string unterminated = "<!-- <resolution><width>800</width><height>600</height>"
                                     "<refresh_rate>30</refresh_rate></resolution>";
    const std::string nonsense = "<vdd_settings><resolutions><resolution>"
                                 "<width>eight hundred</width><height>600</height>"
                                 "<refresh_rate>thirty</refresh_rate></resolution></resolutions>";

    EXPECT_EQ(render_vdd_settings({tablet}, oversized), plain);
    EXPECT_EQ(render_vdd_settings({tablet}, unterminated), plain);
    EXPECT_EQ(render_vdd_settings({tablet}, nonsense), plain);
}

} // namespace

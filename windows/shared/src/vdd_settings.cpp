#include <osplay/win/vdd_settings.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <optional>
#include <ostream>
#include <sstream>
#include <string_view>
#include <vector>

namespace osplay::win {
namespace {

// (fork) Osplay's modes lie between the two comments kOwnModesBegin and kOwnModesEnd; everything
// else in the file is another program's. This bounds what is kept of it, so a damaged file cannot
// make this one enormous.
constexpr std::size_t kMaxForeignModes = 256;
constexpr std::size_t kMaxForeignRates = 64;

std::string xml_escaped(const std::string& text) {
    std::string escaped;
    escaped.reserve(text.size());
    for (const char c : text) {
        switch (c) {
        case '&':
            escaped += "&amp;";
            break;
        case '<':
            escaped += "&lt;";
            break;
        case '>':
            escaped += "&gt;";
            break;
        case '"':
            escaped += "&quot;";
            break;
        case '\'':
            escaped += "&apos;";
            break;
        default:
            escaped += c;
        }
    }
    return escaped;
}

// The driver parses refresh rates with stof(), so "59.94" and "60" both work.
std::string refresh_rate_text(std::uint32_t millihertz) {
    constexpr std::uint32_t kMilli = 1000;
    std::string text = std::to_string(millihertz / kMilli);
    if (const std::uint32_t fraction = millihertz % kMilli; fraction != 0) {
        std::string digits = std::to_string(fraction);
        digits.insert(0, 3 - digits.size(), '0');
        while (digits.back() == '0') {
            digits.pop_back();
        }
        text += "." + digits;
    }
    return text;
}

/// A mode as the file lists it.
struct Mode {
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t millihertz;
};

bool same_mode(const Mode& a, const Mode& b) {
    return a.width == b.width && a.height == b.height && a.millihertz == b.millihertz;
}

/// What another program put into the file: its modes, and the refresh rates that the driver
/// adds to every resolution.
struct ForeignSettings {
    std::vector<Mode> modes;
    std::vector<std::uint32_t> global_rates;
};

std::string_view trimmed(std::string_view text) {
    constexpr std::string_view kBlank = " \t\r\n";
    const auto begin = text.find_first_not_of(kBlank);
    if (begin == std::string_view::npos) {
        return {};
    }
    return text.substr(begin, text.find_last_not_of(kBlank) - begin + 1);
}

/// The whole number a value starts with, as the driver reads it with stoi(); none without one.
std::optional<std::uint32_t> leading_integer(std::string_view text) {
    // strtoull() reads on until a character cannot belong to a number, so it needs a copy to stop
    // at.
    const std::string value(text);
    char* end = nullptr;
    const unsigned long long number = std::strtoull(value.c_str(), &end, 10);
    if (end == value.c_str() || number > std::numeric_limits<std::uint32_t>::max()) {
        return std::nullopt;
    }
    return static_cast<std::uint32_t>(number);
}

/// The refresh rate a value starts with, in millihertz, as the driver reads it with stof().
std::optional<std::uint32_t> leading_rate(std::string_view text) {
    // strtof() reads on until a character cannot belong to a number, so it needs a copy to stop at.
    const std::string value(text);
    char* end = nullptr;
    const float rate = std::strtof(value.c_str(), &end);
    if (end == value.c_str() || !std::isfinite(rate) || rate <= 0.0F || rate > 1000.0F) {
        return std::nullopt;
    }
    return static_cast<std::uint32_t>(std::lround(rate * 1000.0F));
}

/// The name of the element a tag opens; empty for a closing tag, a comment or a declaration.
std::string_view opened_element(std::string_view tag) {
    if (tag.starts_with("</") || tag.starts_with("<!") || tag.starts_with("<?")) {
        return {};
    }
    const std::string_view name = tag.substr(1);
    return name.substr(0, name.find_first_of(" \t\r\n/>"));
}

/// Takes note of one element's text, as the driver does when it loads the file: a width and a
/// height followed by a refresh rate make one mode.
void read_element(std::string_view element, std::string_view value, Mode& pending,
                  ForeignSettings& foreign) {
    if (element == "width") {
        if (const auto number = leading_integer(value)) {
            pending.width = *number;
        }
    } else if (element == "height") {
        if (const auto number = leading_integer(value)) {
            pending.height = *number;
        }
    } else if (element == "refresh_rate") {
        if (const auto rate = leading_rate(value)) {
            pending.millihertz = *rate;
            const bool listed = std::ranges::any_of(
                foreign.modes, [&](const Mode& mode) { return same_mode(mode, pending); });
            if (!listed && foreign.modes.size() < kMaxForeignModes) {
                foreign.modes.push_back(pending);
            }
        }
    } else if (element == "g_refresh_rate") {
        if (const auto rate = leading_integer(value); rate && *rate > 0) {
            const auto listed = std::ranges::find(foreign.global_rates, *rate);
            if (listed == foreign.global_rates.end() &&
                foreign.global_rates.size() < kMaxForeignRates) {
                foreign.global_rates.push_back(*rate);
            }
        }
    }
}

/// What another program put into the settings file. The text is read the way the driver reads
/// it, element by element, so exactly what the driver offers those devices is kept. A file this
/// cannot make sense of keeps nothing.
ForeignSettings foreign_settings(const std::string& existing) {
    ForeignSettings foreign;
    if (existing.empty() || existing.size() > kMaxVddSettingsBytes) {
        return foreign;
    }
    // Osplay's own block lies between its two comments, and the render replaces that.
    const std::size_t own_begin = existing.find(kOwnModesBegin);
    const std::size_t own_end =
        own_begin == std::string::npos ? std::string::npos : existing.find(kOwnModesEnd, own_begin);

    Mode pending{};
    std::size_t at = 0;
    while ((at = existing.find('<', at)) != std::string::npos) {
        std::size_t end = existing.find('>', at + 1);
        if (std::string_view(existing).substr(at, 4) == "<!--") {
            end = existing.find("-->", at + 4);
            end = end == std::string::npos ? end : end + 2;
        }
        if (end == std::string::npos) {
            break; // unterminated markup: nothing after it is another program's setting
        }
        const std::string_view tag{existing.data() + at, end - at + 1};
        const std::size_t next = existing.find('<', end + 1);
        const std::size_t text_end = next == std::string::npos ? existing.size() : next;
        // The tags between the two comments are Osplay's own block; everything else is foreign.
        const bool foreign_tag = own_end == std::string::npos || at < own_begin || at > own_end;
        if (foreign_tag) {
            const auto element = opened_element(tag);
            if (!element.empty()) {
                read_element(element, trimmed({existing.data() + end + 1, text_end - end - 1}),
                             pending, foreign);
            }
        }
        at = next;
    }
    return foreign;
}

/// One <resolution> element, indented as in the rest of the file.
void write_resolution(std::ostream& xml, const Mode& mode) {
    xml << "        <resolution>\n"
        << "            <width>" << mode.width << "</width>\n"
        << "            <height>" << mode.height << "</height>\n"
        << "            <refresh_rate>" << refresh_rate_text(mode.millihertz) << "</refresh_rate>\n"
        << "        </resolution>\n";
}

} // namespace

std::string render_vdd_settings(const std::vector<helper::MonitorConfig>& monitors,
                                const std::string& existing) {
    const helper::MonitorConfig& first = monitors.front();
    const std::string gpu = first.gpu_name.empty() ? "default" : xml_escaped(first.gpu_name);
    const ForeignSettings foreign = foreign_settings(existing);
    std::ostringstream xml;
    xml << "<?xml version='1.0' encoding='utf-8'?>\n"
        << "<!-- Generated by Osplay. Its own modes, between the two marks, are rewritten before "
           "every session; everything else here is kept. -->\n"
        << "<vdd_settings>\n"
        << "    <monitors>\n"
        << "        <count>1</count>\n"
        << "    </monitors>\n"
        << "    <gpu>\n"
        << "        <friendlyname>" << gpu << "</friendlyname>\n"
        << "    </gpu>\n"
        << "    <global>\n";
    for (const std::uint32_t rate : foreign.global_rates) {
        xml << "        <g_refresh_rate>" << rate << "</g_refresh_rate>\n";
    }
    xml << "    </global>\n"
        << "    <resolutions>\n";
    // MttVDD uses the first mode as its preferred mode on every device. Preserve the other
    // program's mode order when it shares this file; the engine sets Osplay's mode separately.
    for (const Mode& mode : foreign.modes) {
        write_resolution(xml, mode);
    }
    xml << "        " << kOwnModesBegin << "\n";
    std::vector<Mode> own;
    for (const helper::MonitorConfig& monitor : monitors) {
        const Mode mode{.width = monitor.width,
                        .height = monitor.height,
                        .millihertz = monitor.refresh_millihertz};
        // Keep shared modes outside Osplay's block so changing sessions cannot remove them.
        if (std::ranges::any_of(foreign.modes,
                                [&](const Mode& listed) { return same_mode(listed, mode); })) {
            continue;
        }
        if (std::ranges::any_of(own, [&](const Mode& listed) { return same_mode(listed, mode); })) {
            continue;
        }
        own.push_back(mode);
        write_resolution(xml, mode);
    }
    xml << "        " << kOwnModesEnd << "\n"
        << "    </resolutions>\n"
        << "    <logging>\n"
        << "        <SendLogsThroughPipe>false</SendLogsThroughPipe>\n"
        << "        <logging>false</logging>\n"
        << "        <debuglogging>false</debuglogging>\n"
        << "    </logging>\n"
        << "    <colour>\n"
        << "        <SDR10bit>false</SDR10bit>\n"
        << "        <HDRPlus>false</HDRPlus>\n"
        << "        <ColourFormat>RGB</ColourFormat>\n"
        << "    </colour>\n"
        // A hardware cursor keeps the pointer out of captured frames; Osplay sends it separately.
        << "    <cursor>\n"
        << "        <HardwareCursor>true</HardwareCursor>\n"
        << "    </cursor>\n"
        << "    <edid>\n"
        << "        <CustomEdid>false</CustomEdid>\n"
        << "    </edid>\n"
        << "</vdd_settings>\n";
    return xml.str();
}

} // namespace osplay::win

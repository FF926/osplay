#pragma once

#include <osplay/win/helper_protocol.hpp>

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace osplay::win {

/// The largest settings file Osplay reads back before rewriting it; a larger one is replaced whole.
inline constexpr std::size_t kMaxVddSettingsBytes = 1024U * 1024U;

/// The comments between which the rendered file keeps Osplay's modes. Everything else in the file
/// is another program's; the driver ignores comments.
inline constexpr std::string_view kOwnModesBegin = "<!-- Osplay modes start -->";
inline constexpr std::string_view kOwnModesEnd = "<!-- Osplay modes end -->";

/// Renders vdd_settings.xml for these virtual monitors: one monitor per driver device and every
/// distinct mode, with existing foreign modes first when present.
///
/// The Virtual Display Driver reads this file only when a device starts, and every device reads
/// the same file. Each device drives one monitor (two on one device stall the whole desktop), which
/// offers every listed mode and starts in the first one; the engine then sets each monitor's own
/// mode. With no foreign modes, the first monitor's mode is preferred. `monitors` must satisfy
/// helper::is_valid().
///
/// `existing` is the file as it is now. Other programs install devices with the same driver, and
/// their devices read this file too, so every mode it holds outside Osplay's own block (between
/// the two comments the renderer writes) stays in order, including modes Osplay also needs. The
/// renderer also keeps the global refresh rates. Without `existing`, there are no foreign modes.
[[nodiscard]] std::string render_vdd_settings(const std::vector<helper::MonitorConfig>& monitors,
                                              const std::string& existing = {});

} // namespace osplay::win

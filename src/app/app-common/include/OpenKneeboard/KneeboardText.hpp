// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <OpenKneeboard/KneeboardApps.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace OpenKneeboard {

/// "A", "A and B", "A, B and C"
std::string JoinNames(const std::vector<std::string>&);

/// The kneeboards that show at least one of the apps, in kneeboard order.
/// `available` is every app in the profile.
std::vector<std::string>
GetKneeboardNames(const Kneeboards&, const Guids& apps, const Guids& available);

/// "No apps", "1 app" or "2 apps"
std::string CountApps(std::size_t);
/// "9 apps. Radio log isn't on any kneeboard." `isAnyKneeboard` is false while
/// there are no kneeboards at all: then it's "9 apps ready to use."
std::string DescribeApps(
  std::size_t count,
  const std::vector<std::string>& notOnKneeboard,
  bool isAnyKneeboard);
/// "and 3 more" for a list that shows only the first `max`, or empty
std::string CountMore(std::size_t count, std::size_t max);

/// "On Main and Notes", or "Not on any kneeboard"
std::string DescribeKneeboards(
  const Kneeboards&,
  const winrt::guid& app,
  const Guids& available);

/// The question about its settings when an app is removed.
std::string RemoveAppText(
  const std::vector<std::string>& kneeboards,
  bool hasOriginalFile);

/// The question about its apps' settings when a plugin is uninstalled.
std::string UninstallPluginText(
  const std::vector<std::string>& apps,
  const std::vector<std::string>& kneeboards);

/// Restoring stopped halfway, because the profile changed.
std::string PartlyRestoredText(
  const std::vector<std::string>& restored,
  const std::vector<std::string>& notRestored);

/// The offer to restore a plugin's apps after it's installed again.
std::string RestorePluginAppsText(
  std::string_view plugin,
  const std::vector<std::string>& apps);

/// In centimeters, with the word for its direction: "17 cm left". Without
/// words, negative values have a sign.
std::string FormatOffset(
  float meters,
  std::string_view negative = {},
  std::string_view positive = {});
/// What `FormatOffset` writes, or a number with a sign. "cm" is optional.
/// Returns meters.
std::optional<float> ParseOffset(
  std::string_view,
  std::string_view negative = {},
  std::string_view positive = {});

/// "72.5\u00b0", "1.25\u00d7"
std::string FormatNumber(float, std::string_view unit, int decimals);
/// The unit is optional.
std::optional<float> ParseNumber(std::string_view, std::string_view unit);

/// "17 cm left, 62 cm below eye level"
std::string DescribePosition(const VRPose&);
/// The same, and how far ahead: "..., 42 cm forward"
std::string DescribeFullPosition(const VRPose&);

/// Rotations are shown with the opposite sign, from -180 to 180.
float RotationToDegrees(float radians);
float DegreesToRotation(float degrees);

}// namespace OpenKneeboard

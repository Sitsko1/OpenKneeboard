// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <OpenKneeboard/KneeboardApps.hpp>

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

/// The offer to restore a plugin's apps after it's installed again.
std::string RestorePluginAppsText(
  std::string_view plugin,
  const std::vector<std::string>& apps);

}// namespace OpenKneeboard

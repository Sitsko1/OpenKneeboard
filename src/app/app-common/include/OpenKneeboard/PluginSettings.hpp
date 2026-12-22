// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <OpenKneeboard/Plugin.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace OpenKneeboard {

/// A message naming the plugin's setting that's wrong, or nullopt.
std::optional<std::string> ValidatePluginSettings(const Plugin::TabType&);

/// Removes the settings that would make `ValidatePluginSettings` fail, and
/// returns why, for plugins that are loaded without being installed by us.
std::vector<std::string> DropInvalidPluginSettings(Plugin::TabType&);

/// False if not a string. Text is limited to 2,048 code points of valid UTF-8;
/// anything else couldn't be saved.
bool IsValidSettingValue(
  const Plugin::TabType::Setting&,
  const nlohmann::json&);

/// Every declared ID with its stored value, or its default if missing or
/// invalid.
nlohmann::json ResolvePluginSettings(
  const Plugin::TabType&,
  const nlohmann::json& stored);

/// Changes `stored`, which only has what differs from the default; `null` if
/// that's nothing. Other entries are left alone, so that another version of the
/// plugin finds them again. Returns false if `stored` is unchanged, including
/// for invalid values and undeclared IDs.
bool SetPluginSetting(
  const Plugin::TabType&,
  nlohmann::json& stored,
  std::string_view id,
  const nlohmann::json& value);

}// namespace OpenKneeboard

// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <nlohmann/json.hpp>

#include <expected>
#include <string>

namespace OpenKneeboard {

// A plugin's answer to a page request, as the page receives it: the reply
// parsed as JSON, or an error ("busy", "plugin stopped", the plugin's own
// text, or "plugin returned invalid JSON"). Used by PluginRuntime.
std::expected<nlohmann::json, std::string> ParseBackendReply(
  std::expected<std::string, std::string>);

}// namespace OpenKneeboard

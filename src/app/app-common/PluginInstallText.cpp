// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/PluginInstallText.hpp>

#include <OpenKneeboard/utf8.hpp>

#include <algorithm>
#include <format>
#include <ranges>

namespace OpenKneeboard {

std::optional<std::string> NormalizePluginComponentPath(std::string_view in) {
  std::string path {in};
  std::ranges::replace(path, '\\', '/');
  if (path.empty() || path.starts_with('/')) {
    return std::nullopt;
  }
  if (path.size() >= 2 && path[1] == ':') {
    return std::nullopt;
  }
  for (const auto segment: std::views::split(path, '/')) {
    if (std::string_view {segment} == "..") {
      return std::nullopt;
    }
  }
  return path;
}

std::vector<std::string> PermissionLines(const Plugin::Permissions& p) {
  std::vector<std::string> ret;
  if (p.mUITab) {
    ret.emplace_back(_("Exchange messages with its own kneeboard pages"));
  }
  if (p.mStoragePluginDir) {
    ret.emplace_back(_("Store its own files on this computer"));
  }
  if (p.mNetHttp) {
    std::string hosts;
    for (const auto& host: p.mNetHttp->mHosts) {
      hosts += (hosts.empty() ? "" : ", ") + host;
    }
    ret.push_back(std::format(_("Connect to: {}"), hosts));
  }
  if (p.mSimDcsRead) {
    ret.emplace_back(
      _("Read your aircraft, position, fuel, route and messages from DCS"));
  }
  return ret;
}

std::string DescribePermissions(const Plugin::Permissions& p) {
  const auto lines = PermissionLines(p);
  if (lines.empty()) {
    return _("This plugin doesn't ask for any permissions.");
  }
  std::string ret;
  for (const auto& line: lines) {
    ret += (ret.empty() ? "" : "\n") + line;
  }
  return ret;
}

}// namespace OpenKneeboard

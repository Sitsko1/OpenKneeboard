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
#include <unordered_set>

namespace OpenKneeboard {

std::optional<std::string> NormalizePluginComponentPath(std::string_view in) {
  std::string path {in};
  std::ranges::replace(path, '\\', '/');
  if (path.empty() || path.starts_with('/') || path.contains('\0')) {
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

std::optional<std::string> ValidatePluginZipEntryNames(
  const std::vector<std::string>& names) {
  std::unordered_set<std::string> seen;
  for (const auto& name: names) {
    auto path = name;
    std::ranges::replace(path, '\\', '/');
    if (
      path.empty() || path.starts_with('/') || path.contains('\0')
      || (path.size() >= 2 && path[1] == ':')) {
      return std::format(_("Invalid entry name in plugin: `{}`"), name);
    }
    std::string key;
    for (const auto segment: std::views::split(path, '/')) {
      std::string_view raw {segment};
      if (raw == ".") {
        continue;
      }
      // Windows ignores trailing dots and spaces in names
      const auto end = raw.find_last_not_of(". ");
      const auto stripped = end == std::string_view::npos
        ? std::string_view {}
        : raw.substr(0, end + 1);
      if (stripped.size() != raw.size() && !raw.empty()) {
        // Also refuses lone `v2.json.`, which would land as `v2.json`
        // without being the entry that was located and validated.
        return std::format(_("Invalid entry name in plugin: `{}`"), name);
      }
      raw = stripped;
      if (raw.empty()) {
        if (std::string_view {segment}.empty()) {
          continue;// trailing slash (directory entry)
        }
        return std::format(_("Invalid entry name in plugin: `{}`"), name);
      }
      key += '/';
      for (const char c: raw) {
        key += (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
      }
    }
    if (!seen.insert(key).second) {
      return std::format(
        _("Plugin contains multiple entries that refer to the same file: `{}`"),
        name);
    }
  }
  return std::nullopt;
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

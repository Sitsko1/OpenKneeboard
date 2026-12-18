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

namespace {

bool IsDosDeviceName(std::string_view segment) {
  std::string base {segment.substr(0, segment.find('.'))};
  while (base.ends_with(' ')) {
    base.pop_back();
  }
  for (auto& c: base) {
    c = (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
  }
  if (base == "con" || base == "prn" || base == "aux" || base == "nul") {
    return true;
  }
  return base.size() == 4 && (base.starts_with("com") || base.starts_with("lpt"))
    && base[3] >= '0' && base[3] <= '9';
}

bool IsAllowedSegment(std::string_view s) {
  const auto alnum = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
      || (c >= '0' && c <= '9');
  };
  if (s.empty() || !(alnum(s.front()) || s.front() == '_' || s.front() == '-')) {
    return false;
  }
  if (s.back() == '.' || s.back() == ' ') {
    return false;
  }
  return std::ranges::all_of(s, [&](char c) {
           return alnum(c) || c == '_' || c == '-' || c == '.' || c == ' ';
         })
    && !IsDosDeviceName(s);
}

struct ZipName {
  std::string mKey;// lower-case, `/`-separated
  bool mIsDirectory {false};
};

std::optional<ZipName> ParseZipName(std::string_view in, bool allowDirectory) {
  std::string path {in};
  std::ranges::replace(path, '\\', '/');
  ZipName ret;
  if (path.ends_with('/')) {
    if (!allowDirectory) {
      return std::nullopt;
    }
    ret.mIsDirectory = true;
    path.pop_back();
  }
  for (const auto segment: std::views::split(path, '/')) {
    const std::string_view s {segment};
    if (!IsAllowedSegment(s)) {
      return std::nullopt;
    }
    ret.mKey += '/';
    for (const char c: s) {
      ret.mKey += (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
    }
  }
  if (ret.mKey.empty()) {
    return std::nullopt;
  }
  return ret;
}

std::string_view StripTrailingDotsAndSpaces(std::string_view s) {
  const auto end = s.find_last_not_of(". ");
  return end == std::string_view::npos ? std::string_view {}
                                       : s.substr(0, end + 1);
}

std::optional<std::string> ValidateLooseNames(
  const std::vector<std::string>& names) {
  for (const auto& name: names) {
    auto path = name;
    std::ranges::replace(path, '\\', '/');
    bool ok = !path.empty() && !path.starts_with('/')
      && path.find_first_of(std::string_view {"\0:", 2}) == std::string::npos;
    for (const auto segment: std::views::split(path, '/')) {
      const std::string_view s {segment};
      // Windows ignores trailing dots and spaces, so `.. ` is `..`
      if (!s.empty() && s != "." && StripTrailingDotsAndSpaces(s).empty()) {
        ok = false;
      }
    }
    if (!ok) {
      return std::format(_("Invalid entry name in plugin: `{}`"), name);
    }
  }
  return std::nullopt;
}

}// namespace

std::optional<std::string> NormalizePluginComponentPath(std::string_view in) {
  if (!ParseZipName(in, false)) {
    return std::nullopt;
  }
  std::string path {in};
  std::ranges::replace(path, '\\', '/');
  return path;
}

std::optional<std::string> ValidatePluginZipEntryNames(
  const std::vector<std::string>& names,
  PluginZipNameMode mode) {
  if (mode == PluginZipNameMode::Loose) {
    return ValidateLooseNames(names);
  }
  std::unordered_set<std::string> seen;
  std::unordered_set<std::string> files;
  std::vector<std::string> keys;
  for (const auto& name: names) {
    const auto parsed = ParseZipName(name, true);
    if (!parsed) {
      return std::format(_("Invalid entry name in plugin: `{}`"), name);
    }
    keys.push_back(parsed->mKey);
    if (!parsed->mIsDirectory) {
      files.insert(parsed->mKey);
    }
    if (!seen.insert(parsed->mKey).second) {
      return std::format(
        _("Plugin contains multiple entries that refer to the same file: `{}`"),
        name);
    }
  }
  // A file can't also be a directory that other entries live in
  for (const auto& key: keys) {
    for (auto pos = key.find('/', 1); pos != std::string::npos;
         pos = key.find('/', pos + 1)) {
      if (files.contains(key.substr(0, pos))) {
        return std::format(
          _("Plugin contains both a file and a directory named `{}`"),
          key.substr(1, pos - 1));
      }
    }
  }
  return std::nullopt;
}

std::optional<size_t> FindPluginZipEntry(
  const std::vector<std::string>& names,
  std::string_view wanted) {
  const auto want = ParseZipName(wanted, false);
  if (!want) {
    return std::nullopt;
  }
  for (size_t i = 0; i < names.size(); ++i) {
    const auto parsed = ParseZipName(names[i], false);
    if (parsed && parsed->mKey == want->mKey) {
      return i;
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

std::expected<std::optional<size_t>, std::string> FindPluginZipManifest(
  const std::vector<std::string>& names,
  std::string_view wanted) {
  std::optional<size_t> found;
  for (size_t i = 0; i < names.size(); ++i) {
    auto path = names[i];
    std::ranges::replace(path, '\\', '/');
    std::string key;
    for (const auto segment: std::views::split(path, '/')) {
      const auto s = StripTrailingDotsAndSpaces(std::string_view {segment});
      if (s.empty() && (std::string_view {segment} == "." || segment.empty())) {
        continue;
      }
      key += key.empty() ? "" : "/";
      for (const char c: s) {
        key += (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
      }
    }
    if (key != wanted) {
      continue;
    }
    if (found) {
      return std::unexpected {std::format(
        _("Plugin contains multiple entries that refer to `{}`"), wanted)};
    }
    found = i;
  }
  return found;
}

}// namespace OpenKneeboard

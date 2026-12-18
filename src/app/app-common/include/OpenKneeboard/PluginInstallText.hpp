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

/// Normalizes a component path from a manifest for lookup in the plugin zip:
/// `\` becomes `/`. Returns nullopt for empty paths, absolute paths, drive
/// letters, and any `..` segment.
std::optional<std::string> NormalizePluginComponentPath(std::string_view);

/// Checks every entry name of a plugin zip before anything is extracted.
/// Returns an error message if any name is empty, absolute, has a drive letter,
/// contains NUL, or has a `..` segment (directory entries ending in `/` are
/// fine), if a segment ends in a dot or space (Windows would drop it), or if
/// two names refer to the same file on Windows (`\` vs `/`, ASCII case).
std::optional<std::string> ValidatePluginZipEntryNames(
  const std::vector<std::string>&);

/// One human-readable line per granted permission, in the order UITab,
/// StoragePluginDir, NetHttp, SimDcsRead. Empty if nothing is granted.
std::vector<std::string> PermissionLines(const Plugin::Permissions&);

/// The lines joined with newlines, or a sentence saying nothing is requested.
std::string DescribePermissions(const Plugin::Permissions&);

}// namespace OpenKneeboard

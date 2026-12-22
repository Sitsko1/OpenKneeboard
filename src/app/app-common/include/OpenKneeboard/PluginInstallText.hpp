// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <OpenKneeboard/Plugin.hpp>

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace OpenKneeboard {

/// Normalizes a component path from a manifest for lookup in the plugin zip:
/// `\` becomes `/`. Returns nullopt unless the path is a file path that
/// follows the same segment rules as `ValidatePluginZipEntryNames`.
std::optional<std::string> NormalizePluginComponentPath(std::string_view);

/// Checks every entry name of a plugin zip before anything is extracted.
/// Returns an error message unless every name is a relative path (`\` is
/// treated as `/`; a trailing `/` marks a directory) whose segments are
/// non-empty, start with `[A-Za-z0-9_-]`, contain only `[A-Za-z0-9._ -]`, do
/// not end in `.` or space, and are not DOS device names (CON, NUL, COM1...).
/// Leading dots, `~`, `:` and non-ASCII are all refused. Also errors if two
/// names collide under ASCII case folding (including file vs directory).
///
/// `Loose` (plugins without a component) only keeps names inside the plugin
/// folder: no empty names, NUL, `:`, absolute paths, or `..` segments. Aliases
/// are caught by create-new-only extraction.
enum class PluginZipNameMode { Strict, Loose };
std::optional<std::string> ValidatePluginZipEntryNames(
  const std::vector<std::string>&,
  PluginZipNameMode = PluginZipNameMode::Strict);

/// Finds the manifest entry (`v2.json` or `v1.json`): the entry whose name,
/// after `\` -> `/`, dropping `.` and empty segments, stripping trailing dots
/// and spaces per segment and ASCII case-folding, equals `wanted`. Nothing if
/// there is none; an error if several entries match.
std::expected<std::optional<size_t>, std::string> FindPluginZipManifest(
  const std::vector<std::string>&,
  std::string_view wanted);

/// The index of the entry in `names` that `wanted` (a file path, same rules)
/// refers to, matched by normalized, case-folded name. Entries whose names are
/// not allowed are never matched.
std::optional<size_t> FindPluginZipEntry(
  const std::vector<std::string>& names,
  std::string_view wanted);

/// Plugin-supplied text (name, author) made safe for the consent dialog:
/// control characters (C0, DEL, C1), zero-width and bidi format characters
/// (U+200B-U+200F, U+2028-U+202E, U+2066-U+2069, U+FEFF) and invalid UTF-8
/// become U+FFFD, so the text can't fake lines or reorder the dialog. More
/// than 100 characters are cut to 100 plus an ellipsis.
std::string PluginDisplayText(std::string_view);

/// The number of code points; nullopt if it isn't valid UTF-8.
std::optional<size_t> CountUTF8Characters(std::string_view);

/// One human-readable line per granted permission, in the order UITab,
/// StoragePluginDir, NetHttp, SimDcsRead. Empty if nothing is granted.
std::vector<std::string> PermissionLines(const Plugin::Permissions&);

/// The lines joined with newlines, or a sentence saying nothing is requested.
std::string DescribePermissions(const Plugin::Permissions&);

}// namespace OpenKneeboard

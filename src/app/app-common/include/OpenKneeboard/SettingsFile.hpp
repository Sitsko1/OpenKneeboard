// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <shims/nlohmann/json.hpp>

#include <filesystem>
#include <functional>

namespace OpenKneeboard {

enum class SettingsFileState {
  Missing,
  Loaded,
  /// Not usable, but there's a copy of it, so it can be overwritten
  Damaged,
  /// Locked, for example. There's no copy: it must not be overwritten with
  /// anything that wasn't based on its content.
  Unreadable,
};

/// Calls `use` with the content; if that throws, the file is damaged.
[[nodiscard]]
SettingsFileState LoadSettingsFile(
  const std::filesystem::path&,
  const std::function<void(const nlohmann::json&)>& use);

/// Beside the file, as `.bad`, without replacing an earlier copy. True if there
/// is one with the same content.
bool KeepSettingsFileCopy(const std::filesystem::path&);

/// If this fails, it's logged, and the file stays as it was.
bool SaveSettingsFile(const std::filesystem::path&, const nlohmann::json&);

}// namespace OpenKneeboard

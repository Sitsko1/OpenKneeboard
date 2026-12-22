// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/NewInstallation.hpp>

namespace OpenKneeboard {

bool IsNewInstallation(const std::filesystem::path& settingsDirectory) {
  // Settings.json is from versions without profiles
  return !(
    std::filesystem::exists(settingsDirectory / "Profiles")
    || std::filesystem::exists(settingsDirectory / "Settings.json"));
}

}// namespace OpenKneeboard

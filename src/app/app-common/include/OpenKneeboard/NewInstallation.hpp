// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <filesystem>

namespace OpenKneeboard {

/// True until the first save. `Profiles.json` doesn't count: it's written
/// before the settings are first loaded.
bool IsNewInstallation(const std::filesystem::path& settingsDirectory);

}// namespace OpenKneeboard

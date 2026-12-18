// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <OpenKneeboard/Plugin.hpp>

#include <cstdint>
#include <span>
#include <string>

namespace OpenKneeboard {

/// Asks the plugin host whether `wasm` is a valid component that imports
/// nothing beyond `permissions`. Returns an empty string on success, otherwise
/// the host's message. Always fails in 32-bit builds: the host is x64 only.
std::string ValidatePluginComponent(
  std::span<const uint8_t> wasm,
  const Plugin::Permissions& permissions);

}// namespace OpenKneeboard

// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <OpenKneeboard/Plugin.hpp>

namespace OpenKneeboard {

/// True if every declared flag is approved, declared `NetHttp` (even with no
/// hosts) is approved, and every declared host is in the approved host list.
bool IsCoveredBy(
  const Plugin::Permissions& declared,
  const Plugin::Permissions& approved) noexcept;

/// Only what is declared but not approved. `mNetHttp` is engaged when declared
/// `NetHttp` is not approved (all declared hosts), or has new hosts (only those).
Plugin::Permissions NewPermissions(
  const Plugin::Permissions& declared,
  const Plugin::Permissions& approved);

}// namespace OpenKneeboard

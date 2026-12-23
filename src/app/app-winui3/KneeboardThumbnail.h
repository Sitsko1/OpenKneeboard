// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

// clang-format off
#include "pch.h"
// clang-format on

#include <OpenKneeboard/ViewsSettings.hpp>

#include <vector>

namespace winrt::OpenKneeboardApp::implementation {

/// Where the kneeboards in `shown` sit, seen from the pilot's seat. Kneeboards
/// that aren't in that view are left out.
Microsoft::UI::Xaml::Controls::Canvas CreateKneeboardThumbnail(
  const std::vector<OpenKneeboard::ViewSettings>& shown,
  const std::vector<OpenKneeboard::ViewSettings>& all,
  Windows::Foundation::Size);

}// namespace winrt::OpenKneeboardApp::implementation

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

#include <OpenKneeboard/KneeboardLayout.hpp>
#include <OpenKneeboard/ViewsSettings.hpp>

#include <span>
#include <vector>

namespace winrt::OpenKneeboardApp::implementation {

/// Styles for drawings are in App.xaml, so that they follow the theme
Microsoft::UI::Xaml::Style GetAppStyle(const wchar_t* key);

Microsoft::UI::Xaml::Media::PointCollection ToPoints(
  std::span<const OpenKneeboard::KneeboardLayout::Point>);

/// Replaces what's in the canvas with the view from the pilot's seat
void DrawSeat(
  const Microsoft::UI::Xaml::Controls::Canvas&,
  const OpenKneeboard::KneeboardLayout::SeatCamera&);

/// Where the kneeboards in `shown` sit, seen from the pilot's seat. Kneeboards
/// that aren't in that view are left out.
Microsoft::UI::Xaml::Controls::Canvas CreateKneeboardThumbnail(
  const std::vector<OpenKneeboard::ViewSettings>& shown,
  const std::vector<OpenKneeboard::ViewSettings>& all,
  Windows::Foundation::Size);

}// namespace winrt::OpenKneeboardApp::implementation

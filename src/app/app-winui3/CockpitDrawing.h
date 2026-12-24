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

#include <array>
#include <span>

namespace winrt::OpenKneeboardApp::implementation {

/// Styles for drawings are in App.xaml, so that they follow the theme
Microsoft::UI::Xaml::Style GetAppStyle(const wchar_t* key);

Microsoft::UI::Xaml::Media::PointCollection ToPoints(
  std::span<const OpenKneeboard::KneeboardLayout::Point>);

/// Replaces what's in the canvas with the view from the pilot's seat. Small
/// ones have less detail.
void DrawSeat(
  const Microsoft::UI::Xaml::Controls::Canvas&,
  const OpenKneeboard::KneeboardLayout::SeatCamera&);

/// Replaces what's in the canvas with the cockpit and the pilot, from above
void DrawCockpitFromAbove(
  const Microsoft::UI::Xaml::Controls::Canvas&,
  const OpenKneeboard::KneeboardLayout::AboveCamera&);

/// The clip and the lines of text on a kneeboard, so that it looks like one
class PageDrawing final {
 public:
  explicit PageDrawing(const Microsoft::UI::Xaml::Controls::Canvas&);
  /// The corners are in the order of `KneeboardLayout::GetCorners`. Nothing
  /// shows if it's too small, or if it's seen from behind.
  void Place(std::span<const OpenKneeboard::KneeboardLayout::Point, 4>) const;

 private:
  Microsoft::UI::Xaml::Controls::Canvas mCanvas;
};

}// namespace winrt::OpenKneeboardApp::implementation

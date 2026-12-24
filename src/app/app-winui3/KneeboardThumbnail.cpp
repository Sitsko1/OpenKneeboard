// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "KneeboardThumbnail.h"
// clang-format on

#include "CockpitDrawing.h"

#include <OpenKneeboard/KneeboardApps.hpp>

#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Shapes.h>

using namespace OpenKneeboard;
using namespace OpenKneeboard::KneeboardLayout;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;

namespace winrt::OpenKneeboardApp::implementation {

Canvas CreateKneeboardThumbnail(
  const std::vector<ViewSettings>& shown,
  const std::vector<ViewSettings>& all,
  const Windows::Foundation::Size size) {
  Canvas canvas;
  canvas.Style(GetAppStyle(L"KneeboardDrawingStyle"));
  canvas.Width(size.Width);
  canvas.Height(size.Height);
  Media::RectangleGeometry clip;
  clip.Rect({0, 0, size.Width, size.Height});
  canvas.Clip(clip);
  // The text next to it says the same
  Automation::AutomationProperties::SetAccessibilityView(
    canvas, Automation::Peers::AccessibilityView::Raw);

  const auto camera = SeatCamera::ForWidth(size.Width);
  DrawSeat(canvas, camera);
  for (const auto& view: shown) {
    const auto settings = ResolveSettings(view, all);
    const auto corners = settings
      ? ProjectKneeboard(
          camera, settings->mPose, settings->mMaximumPhysicalSize)
      : std::nullopt;
    if (!corners) {
      continue;
    }
    Shapes::Polygon shape;
    shape.Style(GetAppStyle(L"SelectedKneeboardShapeStyle"));
    shape.StrokeThickness(2);
    shape.Points(ToPoints(*corners));
    canvas.Children().Append(shape);
    Canvas page;
    canvas.Children().Append(page);
    PageDrawing {page}.Place(*corners);
  }
  return canvas;
}

}// namespace winrt::OpenKneeboardApp::implementation

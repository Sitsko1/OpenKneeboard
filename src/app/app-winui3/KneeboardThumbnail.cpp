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

#include <OpenKneeboard/KneeboardApps.hpp>

#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Shapes.h>

#include <array>

using namespace OpenKneeboard;
using namespace OpenKneeboard::KneeboardLayout;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;

namespace winrt::OpenKneeboardApp::implementation {

winrt::Microsoft::UI::Xaml::Style GetAppStyle(const wchar_t* key) {
  return Application::Current()
    .Resources()
    .Lookup(box_value(key))
    .as<winrt::Microsoft::UI::Xaml::Style>();
}

Media::PointCollection ToPoints(
  const std::span<const KneeboardLayout::Point> points) {
  Media::PointCollection ret;
  for (const auto& point: points) {
    ret.Append({point.mX, point.mY});
  }
  return ret;
}

void DrawSeat(const Canvas& canvas, const SeatCamera& camera) {
  canvas.Children().Clear();
  const auto style = GetAppStyle(L"SeatShapeStyle");
  const auto add = [&](const std::array<Vec3, 4>& corners) {
    std::vector<KneeboardLayout::Point> points;
    for (const auto& corner: corners) {
      if (const auto point = Project(camera, corner)) {
        points.push_back(*point);
      }
    }
    Shapes::Polygon shape;
    shape.Style(style);
    shape.Points(ToPoints(points));
    canvas.Children().Append(shape);
  };

  // The instrument panel, and three displays on it
  add(
    {Vec3 {-0.5f, -0.1f, -0.8f},
     {0.5f, -0.1f, -0.8f},
     {0.42f, -0.55f, -0.72f},
     {-0.42f, -0.55f, -0.72f}});
  for (const auto x: {-0.24f, 0.0f, 0.24f}) {
    add(
      {Vec3 {x - 0.09f, -0.2f, -0.78f},
       {x + 0.09f, -0.2f, -0.78f},
       {x + 0.09f, -0.38f, -0.75f},
       {x - 0.09f, -0.38f, -0.75f}});
  }
  for (const auto side: {-1.0f, 1.0f}) {
    // Console
    add(
      {Vec3 {side * 0.36f, -0.52f, -0.75f},
       {side * 0.62f, -0.52f, -0.75f},
       {side * 0.56f, -0.52f, -0.3f},
       {side * 0.34f, -0.52f, -0.3f}});
    // Leg
    add(
      {Vec3 {side * 0.08f, -0.72f, -0.62f},
       {side * 0.25f, -0.72f, -0.62f},
       {side * 0.27f, -0.74f, -0.24f},
       {side * 0.05f, -0.74f, -0.24f}});
  }

  const auto bottom = Project(camera, {0, -0.72f, -0.5f});
  const auto top = Project(camera, {0, -0.5f, -0.5f});
  if (!(bottom && top)) {
    return;
  }
  Shapes::Line stick;
  stick.Style(style);
  stick.X1(bottom->mX);
  stick.Y1(bottom->mY);
  stick.X2(top->mX);
  stick.Y2(top->mY);
  stick.StrokeThickness(camera.mScale * 0.03);
  stick.StrokeEndLineCap(Media::PenLineCap::Round);
  stick.StrokeStartLineCap(Media::PenLineCap::Round);
  canvas.Children().Append(stick);
  Shapes::Ellipse grip;
  grip.Style(style);
  grip.Width(camera.mScale * 0.07);
  grip.Height(camera.mScale * 0.1);
  Canvas::SetLeft(grip, top->mX - (camera.mScale * 0.035));
  Canvas::SetTop(grip, top->mY - (camera.mScale * 0.05));
  canvas.Children().Append(grip);
}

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
  }
  return canvas;
}

}// namespace winrt::OpenKneeboardApp::implementation

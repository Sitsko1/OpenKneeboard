// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "CockpitDrawing.h"
// clang-format on

#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Shapes.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <numbers>
#include <vector>

using namespace OpenKneeboard;
using namespace OpenKneeboard::KneeboardLayout;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;

using LayoutPoint = OpenKneeboard::KneeboardLayout::Point;

namespace winrt::OpenKneeboardApp::implementation {

namespace {

/// The clip and the text would be a smudge
constexpr float MinPageArea = 300;
/// The switches and the displays' contents would be too
constexpr float MinDetailScale = 100;

constexpr auto Pi = std::numbers::pi_v<float>;

using Outline = std::vector<Vec3>;

/// In the axes of `KneeboardLayout`: meters from the pilot's eyes
class CockpitDrawing final {
 public:
  using Projection = std::function<std::optional<LayoutPoint>(const Vec3&)>;

  CockpitDrawing(const Canvas& canvas, Projection project)
    : mCanvas(canvas),
      mProject(std::move(project)) {
    canvas.Children().Clear();
  }

  void Add(const Outline& outline, const wchar_t* style, double stroke = 0) {
    std::vector<LayoutPoint> points;
    for (const auto& it: outline) {
      const auto point = mProject(it);
      if (!point) {
        return;
      }
      points.push_back(*point);
    }
    this->Add(points, style, stroke);
  }

  void
  Add(const std::vector<LayoutPoint>& points, const wchar_t* style, double stroke) {
    Shapes::Polygon shape;
    shape.Style(GetAppStyle(style));
    shape.StrokeThickness(stroke);
    shape.Points(ToPoints(points));
    mCanvas.Children().Append(shape);
  }

  /// On both sides of the cockpit
  void
  AddPair(Outline outline, const wchar_t* style, const double stroke = 0) {
    this->Add(outline, style, stroke);
    for (auto& it: outline) {
      it.x = -it.x;
    }
    this->Add(outline, style, stroke);
  }

 private:
  Canvas mCanvas;
  Projection mProject;
};

/// One of assets/cockpit, which are drawn for the cameras of `KneeboardLayout`.
/// It covers the shapes, which are for high contrast.
void AddImage(
  const Canvas& canvas,
  const wchar_t* style,
  const Windows::Foundation::Rect& rect) {
  Image image;
  image.Style(GetAppStyle(style));
  image.Width(rect.Width);
  image.Height(rect.Height);
  Canvas::SetLeft(image, rect.X);
  Canvas::SetTop(image, rect.Y);
  canvas.Children().Append(image);
}

/// A horizontal rectangle
Outline
MakeRect(float left, float right, float front, float back, float y = 0) {
  return {{left, y, front}, {right, y, front}, {right, y, back}, {left, y, back}};
}

/// A horizontal ellipse, or with a higher power, a rounded rectangle
Outline MakeRound(
  const Vec3& center,
  const float radiusX,
  const float radiusZ,
  const int count = 20,
  const float power = 2) {
  const auto bend = [power](const float value) {
    return std::copysign(std::pow(std::abs(value), 2 / power), value);
  };
  Outline ret;
  for (int i = 0; i < count; ++i) {
    const auto angle = 2 * Pi * i / count;
    ret.push_back(
      center
      + Vec3 {
        radiusX * bend(std::cos(angle)), 0, radiusZ * bend(std::sin(angle))});
  }
  return ret;
}

/// The right thigh, from the hip to the knee and back
Outline MakeLeg() {
  constexpr int count = 12;
  constexpr float kneeZ = -0.64f;
  constexpr float kneeWidth = 0.074f;
  const auto getPoint = [](const float t, const float side) {
    return Vec3 {
      std::lerp(0.185f, 0.13f, t) + (side * (kneeWidth + (0.034f * t))),
      std::lerp(-0.665f, -0.735f, t),
      kneeZ + (0.58f * t),
    };
  };
  Outline ret;
  for (int i = count; i >= 0; --i) {
    ret.push_back(getPoint(static_cast<float>(i) / count, -1));
  }
  for (int i = 1; i < 10; ++i) {
    const auto angle = Pi * i / 10;
    ret.push_back({
      0.185f - (kneeWidth * std::cos(angle)),
      -0.665f - (0.012f * std::sin(angle)),
      kneeZ - (0.055f * std::sin(angle)),
    });
  }
  for (int i = 0; i <= count; ++i) {
    ret.push_back(getPoint(static_cast<float>(i) / count, 1));
  }
  return ret;
}

/// From left to right, highest or farthest in the middle
Outline MakeArch(
  const float halfWidth,
  const Vec3& ends,
  const Vec3& rise,
  const int count = 20) {
  Outline ret;
  for (int i = 0; i <= count; ++i) {
    const auto x = (2.0f * i / count) - 1;
    ret.push_back(ends + (rise * (1 - (x * x))) + Vec3 {x * halfWidth, 0, 0});
  }
  return ret;
}

Outline Join(Outline there, const Outline& back) {
  there.insert(there.end(), back.rbegin(), back.rend());
  return there;
}

/// Something on the instrument panel, which leans away from the pilot. `mTop`
/// and `mBottom` are shares of the panel's height.
struct PanelArea {
  float mCenter, mWidth, mTop, mBottom;

  static constexpr float PanelHeight = 0.33f;

  static Vec3 OnPanel(const float x, const float v) {
    return {x, -0.215f - (0.315f * v), -0.85f + (0.1f * v)};
  }

  /// `x` and `y` are from 0 to 1, from the top left
  Vec3 At(const float x, const float y) const {
    return OnPanel(
      mCenter + (mWidth * (x - 0.5f)), std::lerp(mTop, mBottom, y));
  }

  Outline GetOutline(const float marginMeters = 0) const {
    const auto x = marginMeters / mWidth;
    const auto y = marginMeters / PanelHeight / (mBottom - mTop);
    return {
      this->At(x, y),
      this->At(1 - x, y),
      this->At(1 - x, 1 - y),
      this->At(x, 1 - y),
    };
  }

  Outline GetCircle(const float centerY, const float radius) const {
    constexpr int count = 24;
    Outline ret;
    for (int i = 0; i < count; ++i) {
      const auto angle = 2 * Pi * i / count;
      ret.push_back(this->At(
        0.5f + (radius * std::cos(angle)),
        centerY + (radius * std::sin(angle))));
    }
    return ret;
  }
};

constexpr PanelArea LeftDisplay {-0.27f, 0.20f, 0.10f, 0.72f};
constexpr PanelArea RightDisplay {0.27f, 0.20f, 0.10f, 0.72f};
constexpr PanelArea CenterDisplay {0, 0.18f, 0.47f, 0.98f};
constexpr PanelArea Keypad {0, 0.16f, 0.09f, 0.42f};

void AddDisplayContents(CockpitDrawing& drawing) {
  constexpr auto style = L"SeatGlowStyle";
  constexpr double stroke = 1.1;
  // A polygon is closed: a line goes there and back
  const auto addLine = [&](const PanelArea& area, const Outline& line) {
    Outline points;
    for (const auto& it: line) {
      points.push_back(area.At(it.x, it.y));
    }
    drawing.Add(Join(points, points), style, stroke);
  };
  drawing.Add(LeftDisplay.GetCircle(0.5f, 0.26f), style, stroke);
  addLine(LeftDisplay, {{0.18f, 0.56f, 0}, {0.82f, 0.44f, 0}});
  addLine(
    LeftDisplay, {{0.42f, 0.5f, 0}, {0.5f, 0.55f, 0}, {0.58f, 0.5f, 0}});
  float y = 0.26f;
  for (const auto right: {0.72f, 0.55f, 0.66f, 0.45f}) {
    addLine(RightDisplay, {{0.2f, y, 0}, {right, y, 0}});
    y += 0.16f;
  }
  drawing.Add(CenterDisplay.GetCircle(0.55f, 0.27f), style, stroke);
  drawing.Add(
    Outline {
      CenterDisplay.At(0.5f, 0.4f),
      CenterDisplay.At(0.42f, 0.62f),
      CenterDisplay.At(0.5f, 0.57f),
      CenterDisplay.At(0.58f, 0.62f),
    },
    style,
    stroke);
}

void AddKeypad(CockpitDrawing& drawing) {
  drawing.Add(Keypad.GetOutline(), L"SeatBezelStyle", 1);
  for (int row = 0; row < 3; ++row) {
    for (int column = 0; column < 4; ++column) {
      const auto x = 0.1f + (column * 0.21f);
      const auto y = 0.12f + (row * 0.29f);
      drawing.Add(
        Outline {
          Keypad.At(x, y),
          Keypad.At(x + 0.15f, y),
          Keypad.At(x + 0.15f, y + 0.2f),
          Keypad.At(x, y + 0.2f),
        },
        L"SeatInsetStyle",
        1);
    }
  }
}

void AddThrottleAndKnobs(CockpitDrawing& drawing) {
  // Just above the consoles
  constexpr float y = -0.515f;
  drawing.Add(
    MakeRound({-0.46f, y, -0.56f}, 0.016f, 0.12f, 28, 4), L"SeatBezelStyle");
  drawing.Add(
    Outline {
      {-0.475f, y, -0.55f},
      {-0.445f, y, -0.55f},
      {-0.445f, -0.46f, -0.55f},
      {-0.475f, -0.46f, -0.55f},
    },
    L"SeatKnobStyle");
  drawing.Add(
    MakeRound({-0.46f, -0.45f, -0.575f}, 0.052f, 0.038f, 28, 4),
    L"SeatKnobStyle",
    1);
  drawing.Add(
    MakeRound({-0.46f, -0.435f, -0.575f}, 0.05f, 0.034f, 28, 4),
    L"SeatStickStyle",
    1);
  for (const auto x: {-0.483f, -0.46f, -0.437f}) {
    drawing.Add(
      MakeRound({x, -0.43f, -0.58f}, 0.007f, 0.007f, 12), L"SeatBezelStyle");
  }
  for (const auto& [x, z]: {
         std::pair {0.40f, -0.69f},
         {0.46f, -0.69f},
         {0.52f, -0.69f},
         {0.40f, -0.53f},
         {0.52f, -0.53f},
         {-0.40f, -0.53f},
         {-0.40f, -0.48f},
         {-0.52f, -0.53f},
         {-0.52f, -0.48f},
       }) {
    const auto radius = x > 0 ? 0.018f : 0.013f;
    drawing.Add(MakeRound({x, y, z}, radius, radius), L"SeatKnobStyle");
  }
}

void AddStick(
  CockpitDrawing& drawing,
  const SeatCamera& camera,
  const bool isDetailed) {
  constexpr Vec3 base {0, -0.74f, -0.5f};
  constexpr Vec3 top {0, -0.56f, -0.49f};
  drawing.Add(MakeRound(base, 0.05f, 0.05f), L"SeatBezelStyle", 1);
  const auto from = Project(camera, base);
  const auto to = Project(camera, top);
  const auto side = Project(camera, top + Vec3 {1, 0, 0});
  if (!(from && to && side)) {
    return;
  }
  // It faces the pilot: flat, in meters from the bottom of the grip
  const auto scale = side->mX - to->mX;
  const auto at = [&](const float x, const float y) {
    return LayoutPoint {to->mX + (x * scale), to->mY + (y * scale)};
  };
  drawing.Add(
    {
      {from->mX - (0.017f * scale), from->mY},
      at(-0.013f, 0),
      at(0.013f, 0),
      {from->mX + (0.017f * scale), from->mY},
    },
    L"SeatKnobStyle",
    0);
  drawing.Add(
    {
      at(-0.018f, 0.035f),
      at(-0.024f, 0),
      at(-0.020f, -0.040f),
      at(-0.030f, -0.065f),
      at(-0.028f, -0.092f),
      at(-0.012f, -0.105f),
      at(0.016f, -0.103f),
      at(0.030f, -0.088f),
      at(0.028f, -0.062f),
      at(0.021f, -0.040f),
      at(0.023f, 0),
      at(0.018f, 0.035f),
    },
    L"SeatStickStyle",
    1);
  if (!isDetailed) {
    return;
  }
  std::vector<LayoutPoint> trigger;
  for (int i = 0; i < 16; ++i) {
    const auto angle = 2 * Pi * i / 16;
    trigger.push_back(
      at(0.0105f * std::cos(angle), -0.078f + (0.01f * std::sin(angle))));
  }
  drawing.Add(trigger, L"SeatBezelStyle", 0);
}

}// namespace

winrt::Microsoft::UI::Xaml::Style GetAppStyle(const wchar_t* key) {
  return Application::Current()
    .Resources()
    .Lookup(box_value(key))
    .as<winrt::Microsoft::UI::Xaml::Style>();
}

Media::PointCollection ToPoints(const std::span<const LayoutPoint> points) {
  Media::PointCollection ret;
  for (const auto& point: points) {
    ret.Append({point.mX, point.mY});
  }
  return ret;
}

void DrawSeat(const Canvas& canvas, const SeatCamera& camera) {
  CockpitDrawing drawing {
    canvas, [&](const Vec3& it) { return Project(camera, it); }};
  const auto isDetailed = camera.mScale >= MinDetailScale;

  // The world outside is in the top corners, and the floor is the rest
  const auto width = 2 * camera.mCenterX;
  const auto height = width * SeatCamera::HeightPerWidth;
  const auto horizon = 0.3f * height;
  drawing.Add(
    {{0, 0}, {width, 0}, {width, horizon}, {0, horizon}},
    L"SeatOutsideStyle",
    0);
  // It overlaps, as there would be a line between them
  drawing.Add(
    {{0, horizon - 1}, {width, horizon - 1}, {width, height}, {0, height}},
    L"SeatFloorStyle",
    0);

  // The canopy's frame, the wall, and its sill
  drawing.AddPair(
    {{0.60f, 0.05f, -0.86f},
     {0.66f, 0.05f, -0.86f},
     {0.68f, -0.30f, -0.80f},
     {0.55f, -0.30f, -0.86f}},
    L"SeatFrameStyle");
  drawing.AddPair(
    {{0.50f, -0.24f, -0.90f},
     {0.62f, -0.27f, -0.84f},
     {0.60f, -0.36f, -0.10f},
     {0.60f, -0.52f, -0.10f},
     {0.60f, -0.75f, -0.40f},
     {0.50f, -0.60f, -0.86f}},
    L"SeatWallStyle");
  drawing.AddPair(
    {{0.545f, -0.235f, -0.90f},
     {0.65f, -0.255f, -0.84f},
     {0.66f, -0.34f, -0.10f},
     {0.60f, -0.36f, -0.10f}},
    L"SeatFrameStyle");

  // The consoles: the side, then the top
  drawing.AddPair(
    {{0.34f, -0.52f, -0.76f},
     {0.33f, -0.52f, -0.12f},
     {0.33f, -0.80f, -0.20f},
     {0.34f, -0.80f, -0.76f}},
    L"SeatFrameStyle");
  drawing.AddPair(
    MakeRect(0.33f, 0.59f, -0.78f, -0.12f, -0.52f), L"SeatConsoleStyle", 1);
  if (isDetailed) {
    for (const auto& [front, back]: {
           std::pair {-0.75f, -0.60f},
           {-0.585f, -0.44f},
           {-0.425f, -0.28f},
         }) {
      drawing.AddPair(
        MakeRect(0.35f, 0.57f, front, back, -0.52f), L"SeatInsetStyle", 0.75);
    }
  }

  drawing.Add(
    Outline {
      PanelArea::OnPanel(-0.5f, 0),
      PanelArea::OnPanel(0.5f, 0),
      PanelArea::OnPanel(0.43f, 1),
      PanelArea::OnPanel(-0.43f, 1),
    },
    L"SeatPanelStyle",
    1);
  // Between the legs
  drawing.Add(
    Outline {
      {-0.12f, -0.53f, -0.75f},
      {0.12f, -0.53f, -0.75f},
      {0.10f, -0.80f, -0.60f},
      {-0.10f, -0.80f, -0.60f},
    },
    L"SeatInsetStyle",
    1);
  for (const auto& display: {LeftDisplay, RightDisplay, CenterDisplay}) {
    drawing.Add(display.GetOutline(), L"SeatBezelStyle", 1);
    drawing.Add(display.GetOutline(0.02f), L"SeatScreenStyle");
  }
  if (isDetailed) {
    AddKeypad(drawing);
    AddDisplayContents(drawing);
    AddThrottleAndKnobs(drawing);
  }
  // The hood over the panel
  drawing.Add(
    Join(
      MakeArch(0.56f, {0, -0.165f, -0.93f}, {0, 0.035f, 0}),
      MakeArch(0.56f, {0, -0.245f, -0.80f}, {0, 0.012f, 0})),
    L"SeatHoodStyle",
    1);

  drawing.Add(
    Outline {
      {-0.22f, -0.77f, -0.44f},
      {0.22f, -0.77f, -0.44f},
      {0.27f, -0.77f, -0.06f},
      {-0.27f, -0.77f, -0.06f},
    },
    L"SeatCushionStyle",
    1);
  drawing.AddPair(MakeLeg(), L"SeatLegStyle", 1);
  AddStick(drawing, camera, isDetailed);
  if (isDetailed) {
    AddImage(canvas, L"CockpitFromSeatStyle", {0, 0, width, height});
  }
}

void DrawCockpitFromAbove(const Canvas& canvas, const AboveCamera& camera) {
  CockpitDrawing drawing {canvas, [&](const Vec3& it) {
                            return std::optional {camera.Project(it)};
                          }};

  // The walls, with the nose at the top
  Outline walls {{0.62f, 0, 0.6f}, {0.62f, 0, -0.62f}};
  for (int i = 1; i < 20; ++i) {
    const auto angle = Pi * i / 20;
    walls.push_back(
      {0.62f * std::cos(angle), 0, -0.62f - (0.42f * std::sin(angle))});
  }
  walls.push_back({-0.62f, 0, -0.62f});
  walls.push_back({-0.62f, 0, 0.6f});
  drawing.Add(walls, L"SeatFloorStyle", 1.5);

  drawing.AddPair(
    MakeRect(0.33f, 0.57f, -0.70f, 0.25f), L"SeatConsoleStyle", 1);
  for (const auto& [front, back]: {
         std::pair {-0.67f, -0.50f},
         {-0.485f, -0.32f},
         {-0.305f, -0.14f},
       }) {
    drawing.AddPair(MakeRect(0.35f, 0.55f, front, back), L"SeatInsetStyle");
  }

  drawing.Add(
    Outline {
      {-0.25f, 0, -0.36f}, {0.25f, 0, -0.36f}, {0.27f, 0, 0.22f}, {-0.27f, 0, 0.22f}},
    L"SeatCushionStyle",
    1);
  drawing.AddPair(MakeLeg(), L"SeatLegStyle", 1);
  drawing.Add(
    Join(
      MakeArch(0.57f, {0, 0, -0.74f}, {0, 0, -0.16f}),
      MakeArch(0.55f, {0, 0, -0.68f}, {})),
    L"SeatHoodStyle",
    1);
  for (const auto x: {-0.25f, 0.0f, 0.25f}) {
    drawing.Add(
      MakeRect(x - 0.09f, x + 0.09f, -0.715f, -0.695f), L"SeatGlowFillStyle");
  }
  drawing.Add(MakeRound({0, 0, -0.47f}, 0.028f, 0.028f), L"SeatStickStyle", 1);

  // The pilot: shoulders, helmet, visor
  drawing.Add(
    MakeRound({0, 0, 0.05f}, 0.235f, 0.095f, 36, 2.8f), L"SeatPilotStyle", 1);
  drawing.Add(MakeRound({}, 0.095f, 0.12f, 28), L"SeatHelmetStyle", 1);
  Outline front;
  Outline back;
  for (int i = 0; i < 11; ++i) {
    const auto angle = (20 + (14 * i)) * Pi / 180;
    front.push_back({0.082f * std::cos(angle), 0, -0.108f * std::sin(angle)});
    back.push_back(
      {0.06f * std::cos(angle), 0, -0.03f - (0.04f * std::sin(angle))});
  }
  drawing.Add(Join(front, back), L"SeatVisorStyle");

  // It's 1.5 by 2.5 meters, with the pilot's head 1.3 meters from the top
  const auto scale = camera.mScale;
  AddImage(
    canvas,
    L"CockpitFromAboveStyle",
    {
      camera.mCenterX - (0.75f * scale),
      camera.mCenterY - (1.3f * scale),
      1.5f * scale,
      2.5f * scale,
    });
}

namespace {

/// On a page that's 1 by 1
struct PageMark {
  float mLeft, mTop, mRight, mBottom;
  const wchar_t* mStyle;
};
constexpr std::array PageMarks {
  PageMark {0.34f, 0.015f, 0.66f, 0.060f, L"PageClipStyle"},
  PageMark {0.12f, 0.130f, 0.58f, 0.185f, L"PageTitleStyle"},
  PageMark {0.12f, 0.270f, 0.88f, 0.295f, L"PageLineStyle"},
  PageMark {0.12f, 0.375f, 0.76f, 0.400f, L"PageLineStyle"},
  PageMark {0.12f, 0.480f, 0.84f, 0.505f, L"PageLineStyle"},
  PageMark {0.12f, 0.585f, 0.62f, 0.610f, L"PageLineStyle"},
  PageMark {0.12f, 0.690f, 0.80f, 0.715f, L"PageLineStyle"},
  PageMark {0.12f, 0.795f, 0.70f, 0.820f, L"PageLineStyle"},
};

}// namespace

PageDrawing::PageDrawing(const Canvas& canvas) : mCanvas(canvas) {
  canvas.IsHitTestVisible(false);
  for (const auto& mark: PageMarks) {
    Shapes::Polygon shape;
    shape.Style(GetAppStyle(mark.mStyle));
    canvas.Children().Append(shape);
  }
}

void PageDrawing::Place(const std::span<const LayoutPoint, 4> corners) const {
  const auto page = PageProjection::ForCorners(corners, MinPageArea);
  mCanvas.Visibility(page ? Visibility::Visible : Visibility::Collapsed);
  if (!page) {
    return;
  }
  for (std::size_t i = 0; i < PageMarks.size(); ++i) {
    const auto& mark = PageMarks.at(i);
    const std::array points {
      page->Project(mark.mLeft, mark.mTop),
      page->Project(mark.mRight, mark.mTop),
      page->Project(mark.mRight, mark.mBottom),
      page->Project(mark.mLeft, mark.mBottom),
    };
    mCanvas.Children()
      .GetAt(static_cast<uint32_t>(i))
      .as<Shapes::Polygon>()
      .Points(ToPoints(points));
  }
}

}// namespace winrt::OpenKneeboardApp::implementation

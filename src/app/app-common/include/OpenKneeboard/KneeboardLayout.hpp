// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <OpenKneeboard/Geometry2D.hpp>
#include <OpenKneeboard/VRSettings.hpp>

#include <directxtk/SimpleMath.h>

#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <vector>

/** Saved VR positions to a drawing, and mouse drags back to positions.
 *
 * World axes are those of `VRKneeboard`: x right, y up, -z forward, in meters.
 * The origin is the pilot's eyes.
 */
namespace OpenKneeboard::KneeboardLayout {

using Vec3 = DirectX::SimpleMath::Vector3;

struct Point {
  float mX {}, mY {};
};

/// Nothing would show without a size
constexpr float MinSize = 0.01f;

/// Seen from the pilot's eyes, looking 35 degrees down.
struct SeatCamera {
  float mScale, mCenterX, mCenterY;
  static constexpr float HeightPerWidth = 420.0f / 640;
  /// Not for the drawing's own height, which is rounded to whole pixels:
  /// resizing the window would show or hide kneeboards near the edge
  static SeatCamera ForWidth(float width);
  /// The nearest point that's this far inside the drawing
  Point GetNearest(Point, float inset) const;
  bool Contains(Point) const;
};

/// Top left, top right, bottom right, bottom left
std::array<Vec3, 4> GetCorners(const VRPose&, Geometry2D::Size<float>);
/// Empty if the point is behind, or nearly level with, the camera
std::optional<Point> Project(const SeatCamera&, const Vec3&);
/// The corners of a kneeboard in the drawing. Empty if a part of it doesn't
/// project, or if its center is outside the drawing.
std::optional<std::array<Point, 4>>
ProjectKneeboard(const SeatCamera&, const VRPose&, Geometry2D::Size<float>);
/// Points of a page, from 0 to 1, to where they are in a drawing
class PageProjection final {
 public:
  /// The corners are in the order of `GetCorners`. Empty if it's smaller than
  /// this, or seen from behind.
  static std::optional<PageProjection> ForCorners(
    std::span<const Point, 4>,
    float minArea);
  Point Project(float x, float y) const;

 private:
  PageProjection() = default;
  Point mOrigin;
  Point mRight;
  Point mDown;
  float mPerspectiveX {};
  float mPerspectiveY {};
};
/// Unit vector from the eyes through a point of the drawing
Vec3 GetDirection(const SeatCamera&, Point);

/// Keeps the distance from the eyes and the rotation. A kneeboard that's in the
/// drawing stops at its edge.
VRPose DragInSeatView(
  const SeatCamera&,
  const VRPose&,
  Geometry2D::Size<float>,
  Point delta);
/// Never changes eye level
VRPose DragFromAbove(const VRPose&, float dxMeters, float dzMeters);
/// Turns to face a grip, given relative to the kneeboard's center
VRPose TurnTo(const VRPose&, float dxMeters, float dzMeters);
/// Along the line from the eyes. Like `DragFromAbove`, keeps it from 0.1 to
/// 3 m, but one that's already outside only can't go further out.
VRPose ChangeDistance(const VRPose&, float meters);
/// Moves one of the corners from `GetCorners` with the mouse. The center stays.
/// Stops where the kneeboard wouldn't be in the drawing anymore.
Geometry2D::Size<float> DragCorner(
  const SeatCamera&,
  const VRPose&,
  Geometry2D::Size<float>,
  std::size_t corner,
  Point delta);

/// Seen from above, with forward at the top
struct AboveCamera {
  /// `mScale` is per meter, and the center is the pilot's head
  float mScale, mCenterX, mCenterY;
  /// Shows all of these kneeboards, and at least 0.8 m ahead and across
  static AboveCamera ForKneeboards(
    float width,
    float height,
    const std::vector<std::array<Vec3, 4>>& corners);
  Point Project(const Vec3&) const;
};

/// One key press: 1 cm
enum class Step {
  Left,
  Right,
  Up,
  Down,
  Farther,
  Nearer,
};
/// Keeps the distance, except for `Farther` and `Nearer`. Doesn't take a
/// kneeboard that's in the drawing out of it.
VRPose
StepInSeatView(const SeatCamera&, const VRPose&, Geometry2D::Size<float>, Step);
/// `Up` and `Down` are away from and toward the pilot, at the same eye level
VRPose StepFromAbove(const VRPose&, Step);
/// `Right` and `Up` are larger
Geometry2D::Size<float> StepSize(Geometry2D::Size<float>, Step);
/// Doesn't hide a kneeboard that's in the drawing
Geometry2D::Size<float> StepSizeInSeatView(
  const SeatCamera&,
  const VRPose&,
  Geometry2D::Size<float>,
  Step);

}// namespace OpenKneeboard::KneeboardLayout

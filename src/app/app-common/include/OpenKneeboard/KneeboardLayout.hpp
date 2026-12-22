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
#include <optional>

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

/// Seen from the pilot's eyes, looking 35 degrees down.
struct SeatCamera {
  float mScale, mCenterX, mCenterY;
  static SeatCamera ForSize(float width, float height);
};

/// Top left, top right, bottom right, bottom left
std::array<Vec3, 4> GetCorners(const VRPose&, Geometry2D::Size<float>);
/// Empty if the point is behind, or nearly level with, the camera
std::optional<Point> Project(const SeatCamera&, const Vec3&);
/// Unit vector from the eyes through a point of the drawing
Vec3 GetDirection(const SeatCamera&, Point);

/// Keeps the distance from the eyes and the rotation
VRPose DragInSeatView(const SeatCamera&, const VRPose&, Point delta);
/// Never changes eye level
VRPose DragFromAbove(const VRPose&, float dxMeters, float dzMeters);
/// Turns to face a grip, given relative to the kneeboard's center
VRPose TurnTo(const VRPose&, float dxMeters, float dzMeters);
/// Along the line from the eyes
VRPose ChangeDistance(const VRPose&, float meters);

}// namespace OpenKneeboard::KneeboardLayout

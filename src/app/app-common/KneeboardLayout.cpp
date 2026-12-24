// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/KneeboardLayout.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

using DirectX::SimpleMath::Matrix;

namespace OpenKneeboard::KneeboardLayout {

namespace {

constexpr float CameraPitch = 35 * std::numbers::pi_v<float> / 180;
constexpr float NearPlane = 0.05f;
constexpr float MinDistance = 0.10f;
constexpr float MaxDistance = 3.00f;
constexpr float StepLength = 0.01f;
/// Rounding would take a kneeboard at the exact edge out of the drawing
constexpr float EdgeInset = 1;

Vec3 GetPosition(const VRPose& pose) {
  return {pose.mX, pose.mEyeY, pose.mZ};
}

VRPose WithPosition(VRPose pose, const Vec3& position) {
  pose.mX = position.x;
  pose.mEyeY = position.y;
  pose.mZ = position.z;
  return pose;
}

/// One that's already outside the limits isn't pulled back to them, but can't
/// go further out
float ClampDistance(
  const float to,
  const float from,
  const float min,
  const float max) {
  return std::clamp(
    to, from > 0 ? std::min(from, min) : min, std::max(from, max));
}

/// The last of the values from `get(0)` to `get(1)` that's in the drawing.
/// `get(0)` is nearly `from`, but can be rounded to just outside.
template <class T, class Get, class IsShown>
T GetLastShown(const T& from, const Get& get, const IsShown& isShown) {
  if (isShown(get(1.0f)) || !isShown(from)) {
    return get(1.0f);
  }
  auto ret = from;
  float shown = 0;
  float hidden = 1;
  for (int i = 0; i < 16; ++i) {
    const auto middle = (shown + hidden) / 2;
    const auto value = get(middle);
    if (isShown(value)) {
      ret = value;
      shown = middle;
    } else {
      hidden = middle;
    }
  }
  return ret;
}

}// namespace

SeatCamera SeatCamera::ForWidth(const float width) {
  return {0.52f * width, 0.5f * width, 0.43f * width * HeightPerWidth};
}

Point SeatCamera::GetNearest(const Point point, const float inset) const {
  // `ForWidth` in reverse
  return {
    std::clamp(point.mX, inset, (2 * mCenterX) - inset),
    std::clamp(point.mY, inset, (mCenterY / 0.43f) - inset),
  };
}

bool SeatCamera::Contains(const Point point) const {
  const auto nearest = this->GetNearest(point, 0);
  return nearest.mX == point.mX && nearest.mY == point.mY;
}

std::array<Vec3, 4> GetCorners(
  const VRPose& pose,
  Geometry2D::Size<float> size) {
  // Must rotate in the same order as VRKneeboard::GetKneeboardPose()
  const auto matrix = Matrix::CreateRotationX(pose.mRX)
    * Matrix::CreateRotationY(pose.mRY) * Matrix::CreateRotationZ(pose.mRZ)
    * Matrix::CreateTranslation(GetPosition(pose));
  const auto x = size.mWidth / 2;
  const auto y = size.mHeight / 2;
  return {
    Vec3::Transform({-x, y, 0}, matrix),
    Vec3::Transform({x, y, 0}, matrix),
    Vec3::Transform({x, -y, 0}, matrix),
    Vec3::Transform({-x, -y, 0}, matrix),
  };
}

std::optional<Point> Project(const SeatCamera& camera, const Vec3& v) {
  const auto sin = std::sin(CameraPitch);
  const auto cos = std::cos(CameraPitch);
  const auto depth = (-v.y * sin) - (v.z * cos);
  if (depth < NearPlane) {
    return std::nullopt;
  }
  const auto up = (v.y * cos) - (v.z * sin);
  return Point {
    camera.mCenterX + (camera.mScale * v.x / depth),
    camera.mCenterY - (camera.mScale * up / depth),
  };
}

std::optional<std::array<Point, 4>> ProjectKneeboard(
  const SeatCamera& camera,
  const VRPose& pose,
  const Geometry2D::Size<float> size) {
  const auto center = Project(camera, GetPosition(pose));
  if (!(center && camera.Contains(*center))) {
    return std::nullopt;
  }
  const auto corners = GetCorners(pose, size);
  std::array<Point, 4> ret;
  for (std::size_t i = 0; i < corners.size(); ++i) {
    const auto point = Project(camera, corners[i]);
    if (!point) {
      return std::nullopt;
    }
    ret[i] = *point;
  }
  return ret;
}

std::optional<PageProjection> PageProjection::ForCorners(
  const std::span<const Point, 4> corners,
  const float minArea) {
  float area = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    const auto& a = corners[i];
    const auto& b = corners[(i + 1) % 4];
    area += ((a.mX * b.mY) - (b.mX * a.mY)) / 2;
  }
  // Clockwise, as down is positive. It's negative from behind.
  if (!(area >= minArea && area > 0)) {
    return std::nullopt;
  }
  // The usual square to quadrilateral projection
  const auto& topLeft = corners[0];
  const auto& topRight = corners[1];
  const auto& bottomRight = corners[2];
  const auto& bottomLeft = corners[3];
  const Point a {topRight.mX - bottomRight.mX, topRight.mY - bottomRight.mY};
  const Point b {
    bottomLeft.mX - bottomRight.mX, bottomLeft.mY - bottomRight.mY};
  const Point sum {
    topLeft.mX - topRight.mX + bottomRight.mX - bottomLeft.mX,
    topLeft.mY - topRight.mY + bottomRight.mY - bottomLeft.mY,
  };
  const auto divisor = (a.mX * b.mY) - (b.mX * a.mY);
  if (std::abs(divisor) < 1e-3f) {
    return std::nullopt;
  }
  PageProjection ret;
  const auto x = ((sum.mX * b.mY) - (b.mX * sum.mY)) / divisor;
  const auto y = ((a.mX * sum.mY) - (sum.mX * a.mY)) / divisor;
  ret.mPerspectiveX = x;
  ret.mPerspectiveY = y;
  ret.mOrigin = topLeft;
  ret.mRight = {
    topRight.mX - topLeft.mX + (x * topRight.mX),
    topRight.mY - topLeft.mY + (x * topRight.mY),
  };
  ret.mDown = {
    bottomLeft.mX - topLeft.mX + (y * bottomLeft.mX),
    bottomLeft.mY - topLeft.mY + (y * bottomLeft.mY),
  };
  return ret;
}

Point PageProjection::Project(const float x, const float y) const {
  const auto depth = 1 + (mPerspectiveX * x) + (mPerspectiveY * y);
  return {
    (mOrigin.mX + (mRight.mX * x) + (mDown.mX * y)) / depth,
    (mOrigin.mY + (mRight.mY * x) + (mDown.mY * y)) / depth,
  };
}

Vec3 GetDirection(const SeatCamera& camera, Point point) {
  const auto sin = std::sin(CameraPitch);
  const auto cos = std::cos(CameraPitch);
  if (camera.mScale <= 0) {
    return Vec3::Forward;
  }
  // At a depth of 1
  const auto x = (point.mX - camera.mCenterX) / camera.mScale;
  const auto up = (camera.mCenterY - point.mY) / camera.mScale;
  Vec3 ret {x, (up * cos) - sin, -((up * sin) + cos)};
  ret.Normalize();
  return ret;
}

VRPose DragInSeatView(
  const SeatCamera& camera,
  const VRPose& pose,
  const Geometry2D::Size<float> size,
  Point delta) {
  const auto position = GetPosition(pose);
  const auto from = Project(camera, position);
  // A click isn't an edit, and a canvas that isn't laid out has no scale
  if (!from || camera.mScale <= 0 || (delta.mX == 0 && delta.mY == 0)) {
    return pose;
  }
  Point to {from->mX + delta.mX, from->mY + delta.mY};
  if (camera.Contains(*from)) {
    // A captured pointer can leave the drawing: go along its edge
    to = camera.GetNearest(to, EdgeInset);
  }
  const auto ret = GetLastShown(
    pose,
    [&](const float part) {
      const Point point {
        std::lerp(from->mX, to.mX, part), std::lerp(from->mY, to.mY, part)};
      return WithPosition(
        pose, GetDirection(camera, point) * position.Length());
    },
    [&](const VRPose& it) {
      return ProjectKneeboard(camera, it, size).has_value();
    });
  return Project(camera, GetPosition(ret)) ? ret : pose;
}

VRPose DragFromAbove(const VRPose& pose, float dxMeters, float dzMeters) {
  if (dxMeters == 0 && dzMeters == 0) {
    return pose;
  }

  // Seen from above, eye level can't change, so the distance limits are applied
  // to the horizontal part alone
  Vec3 ground {pose.mX + dxMeters, 0, pose.mZ + dzMeters};
  const auto length = ground.Length();
  const auto limit = [y = pose.mEyeY](float distance) {
    return std::sqrt(std::max(0.0f, (distance * distance) - (y * y)));
  };
  const auto clamped = ClampDistance(
    length,
    Vec3 {pose.mX, 0, pose.mZ}.Length(),
    limit(MinDistance),
    limit(MaxDistance));
  if (clamped != length) {
    if (length == 0) {
      ground = {pose.mX, 0, pose.mZ};
      if (ground.LengthSquared() == 0) {
        ground = Vec3::Forward;
      }
    }
    ground.Normalize();
    ground *= clamped;
  }
  return WithPosition(pose, {ground.x, pose.mEyeY, ground.z});
}

VRPose TurnTo(const VRPose& pose, float dxMeters, float dzMeters) {
  if (dxMeters == 0 && dzMeters == 0) {
    return pose;
  }
  auto ret = pose;
  // Zero faces +z, toward the pilot
  ret.mRY = std::atan2(dxMeters, dzMeters);
  return ret;
}

VRPose ChangeDistance(const VRPose& pose, float meters) {
  auto direction = GetPosition(pose);
  const auto distance = direction.Length();
  if (distance > 0) {
    direction /= distance;
  } else {
    direction = Vec3::Forward;
  }
  return WithPosition(
    pose,
    direction
      * ClampDistance(distance + meters, distance, MinDistance, MaxDistance));
}

Geometry2D::Size<float> DragCorner(
  const SeatCamera& camera,
  const VRPose& pose,
  const Geometry2D::Size<float> size,
  const std::size_t corner,
  const Point delta) {
  const auto corners = GetCorners(pose, size);
  const auto from = Project(camera, corners.at(corner));
  if (!from || camera.mScale <= 0 || (delta.mX == 0 && delta.mY == 0)) {
    return size;
  }

  // Where the pointer is on the kneeboard's plane. From the rotation, as a
  // kneeboard without a size has no sides.
  const auto center = GetPosition(pose);
  const auto axes = GetCorners(pose, {2, 2});
  const auto right = axes[2] - ((axes[2] + axes[3]) / 2);
  const auto down = axes[2] - ((axes[1] + axes[2]) / 2);
  const auto normal = right.Cross(down);
  const auto direction =
    GetDirection(camera, {from->mX + delta.mX, from->mY + delta.mY});
  const auto slope = direction.Dot(normal);
  if (std::abs(slope) < 1e-3f) {
    return size;
  }
  const auto distance = center.Dot(normal) / slope;
  if (distance <= 0) {
    return size;
  }
  const auto offset = (direction * distance) - center;
  const auto isRight = corner == 1 || corner == 2;
  const auto isBottom = corner >= 2;
  const auto toSize = [](const float half, const float before) {
    return std::clamp(2 * half, MinSize, std::max(before, MaxDistance));
  };
  const Geometry2D::Size<float> to {
    toSize(offset.Dot(right) * (isRight ? 1 : -1), size.mWidth),
    toSize(offset.Dot(down) * (isBottom ? 1 : -1), size.mHeight),
  };
  return GetLastShown(
    size,
    [&](const float part) {
      return Geometry2D::Size<float> {
        std::lerp(size.mWidth, to.mWidth, part),
        std::lerp(size.mHeight, to.mHeight, part),
      };
    },
    [&](const auto& it) {
      return ProjectKneeboard(camera, pose, it).has_value();
    });
}

AboveCamera AboveCamera::ForKneeboards(
  const float width,
  const float height,
  const std::vector<std::array<Vec3, 4>>& kneeboards) {
  // For the names and the turn grip
  constexpr float margin = 32;
  constexpr float bottom = 44;

  float ahead = 0.8f;
  float behind = 0;
  float side = 0.4f;
  for (const auto& corners: kneeboards) {
    for (const auto& corner: corners) {
      ahead = std::max(ahead, -corner.z);
      behind = std::max(behind, corner.z);
      side = std::max(side, std::abs(corner.x));
    }
  }
  const auto scale = std::max(
    0.0f,
    std::min(
      ((width / 2) - margin) / side,
      (height - margin - bottom) / (ahead + behind)));
  return {scale, width / 2, height - bottom - (behind * scale)};
}

Point AboveCamera::Project(const Vec3& v) const {
  return {mCenterX + (v.x * mScale), mCenterY + (v.z * mScale)};
}

VRPose StepInSeatView(
  const SeatCamera& camera,
  const VRPose& pose,
  const Geometry2D::Size<float> size,
  const Step step) {
  const auto unlessHidden = [&](const VRPose& to) {
    return ProjectKneeboard(camera, pose, size)
        && !ProjectKneeboard(camera, to, size)
      ? pose
      : to;
  };
  if (step == Step::Farther || step == Step::Nearer) {
    return unlessHidden(
      ChangeDistance(pose, step == Step::Farther ? StepLength : -StepLength));
  }
  const auto position = GetPosition(pose);
  const auto distance = position.Length();
  if (distance == 0) {
    return pose;
  }

  // Along a circle around the eyes, toward this direction of the drawing
  const Vec3 up {0, std::cos(CameraPitch), -std::sin(CameraPitch)};
  const auto toward = step == Step::Left ? Vec3::Left
    : step == Step::Right                ? Vec3::Right
    : step == Step::Up                   ? up
                                         : -up;
  const auto from = position / distance;
  auto along = toward - (from * from.Dot(toward));
  const auto length = along.Length();
  const auto angle = StepLength / distance;
  if (length == 0 || angle > std::atan2(length, from.Dot(toward))) {
    // It's as far in that direction as it gets
    return pose;
  }
  along /= length;
  const auto to =
    ((from * std::cos(angle)) + (along * std::sin(angle))) * distance;
  return unlessHidden(WithPosition(pose, to));
}

VRPose StepFromAbove(const VRPose& pose, const Step step) {
  switch (step) {
    case Step::Left:
      return DragFromAbove(pose, -StepLength, 0);
    case Step::Right:
      return DragFromAbove(pose, StepLength, 0);
    case Step::Up:
      return DragFromAbove(pose, 0, -StepLength);
    case Step::Down:
      return DragFromAbove(pose, 0, StepLength);
    case Step::Farther:
      return ChangeDistance(pose, StepLength);
    case Step::Nearer:
      return ChangeDistance(pose, -StepLength);
  }
  return pose;
}

Geometry2D::Size<float> StepSize(
  Geometry2D::Size<float> size,
  const Step step) {
  const auto change = [](float& value, const float by) {
    value = std::max(value + by, MinSize);
  };
  switch (step) {
    case Step::Left:
      change(size.mWidth, -StepLength);
      break;
    case Step::Right:
      change(size.mWidth, StepLength);
      break;
    case Step::Up:
      change(size.mHeight, StepLength);
      break;
    case Step::Down:
      change(size.mHeight, -StepLength);
      break;
    default:
      break;
  }
  return size;
}

Geometry2D::Size<float> StepSizeInSeatView(
  const SeatCamera& camera,
  const VRPose& pose,
  const Geometry2D::Size<float> size,
  const Step step) {
  const auto to = StepSize(size, step);
  return ProjectKneeboard(camera, pose, size)
      && !ProjectKneeboard(camera, pose, to)
    ? size
    : to;
}

}// namespace OpenKneeboard::KneeboardLayout

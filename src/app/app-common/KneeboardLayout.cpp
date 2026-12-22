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

Vec3 GetPosition(const VRPose& pose) {
  return {pose.mX, pose.mEyeY, pose.mZ};
}

VRPose WithPosition(VRPose pose, const Vec3& position) {
  pose.mX = position.x;
  pose.mEyeY = position.y;
  pose.mZ = position.z;
  return pose;
}

}// namespace

SeatCamera SeatCamera::ForSize(float width, float height) {
  return {0.52f * width, 0.5f * width, 0.43f * height};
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

Vec3 GetDirection(const SeatCamera& camera, Point point) {
  const auto sin = std::sin(CameraPitch);
  const auto cos = std::cos(CameraPitch);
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
  Point delta) {
  const auto position = GetPosition(pose);
  const auto from = Project(camera, position);
  if (!from) {
    return pose;
  }
  const auto direction
    = GetDirection(camera, {from->mX + delta.mX, from->mY + delta.mY});
  return WithPosition(pose, direction * position.Length());
}

VRPose DragFromAbove(const VRPose& pose, float dxMeters, float dzMeters) {
  const auto moved = WithPosition(
    pose, GetPosition(pose) + Vec3 {dxMeters, 0, dzMeters});
  // Only applies the distance limits
  return ChangeDistance(moved, 0);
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
    direction * std::clamp(distance + meters, MinDistance, MaxDistance));
}

}// namespace OpenKneeboard::KneeboardLayout

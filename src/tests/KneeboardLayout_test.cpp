// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/KneeboardLayout.hpp>
#include <OpenKneeboard/SHM.hpp>
#include <OpenKneeboard/VRKneeboard.hpp>

#include <gtest/gtest.h>

#include <numbers>

using namespace OpenKneeboard;
using namespace OpenKneeboard::KneeboardLayout;

namespace {

class TestableVRKneeboard : public VRKneeboard {
 public:
  using VRKneeboard::GetLayers;
};

constexpr auto Cam = [] { return SeatCamera::ForSize(640, 420); };

Vec3 Position(const VRPose& pose) {
  return {pose.mX, pose.mEyeY, pose.mZ};
}

void ExpectNear(const Vec3& a, const Vec3& b) {
  EXPECT_NEAR(a.x, b.x, 1e-4f);
  EXPECT_NEAR(a.y, b.y, 1e-4f);
  EXPECT_NEAR(a.z, b.z, 1e-4f);
}

void ExpectSameRotation(const VRPose& a, const VRPose& b) {
  EXPECT_EQ(a.mRX, b.mRX);
  EXPECT_EQ(a.mRY, b.mRY);
  EXPECT_EQ(a.mRZ, b.mRZ);
}

}// namespace

TEST(KneeboardLayout, ProjectsKnownPoint) {
  const auto p = Project(Cam(), {-0.17f, -0.62f, -0.42f});
  ASSERT_TRUE(p);
  EXPECT_NEAR(p->mX, 239.1f, 0.2f);
  EXPECT_NEAR(p->mY, 307.6f, 0.2f);
}

TEST(KneeboardLayout, BehindThePilotDoesNotProject) {
  EXPECT_FALSE(Project(Cam(), {0, 0, 0.5f}));
}

TEST(KneeboardLayout, DirectionInvertsProject) {
  for (const auto& v: {
         Vec3 {0, -0.7f, -0.4f},
         Vec3 {-0.17f, -0.62f, -0.42f},
         Vec3 {0.5f, -0.2f, -1.0f},
         Vec3 {0.3f, 0.4f, -2.0f},
         Vec3 {-0.8f, -1.5f, 0.2f},
       }) {
    const auto p = Project(Cam(), v);
    ASSERT_TRUE(p);
    ExpectNear(GetDirection(Cam(), *p) * v.Length(), v);
  }
}

TEST(KneeboardLayout, SeatDragKeepsDistanceAndRotation) {
  const VRPose before {};
  const auto after = DragInSeatView(Cam(), before, {30, -20});
  EXPECT_NEAR(Position(after).Length(), Position(before).Length(), 1e-4f);
  ExpectSameRotation(after, before);

  const auto from = Project(Cam(), Position(before));
  const auto to = Project(Cam(), Position(after));
  ASSERT_TRUE(from && to);
  EXPECT_NEAR(to->mX, from->mX + 30, 0.05f);
  EXPECT_NEAR(to->mY, from->mY - 20, 0.05f);
}

TEST(KneeboardLayout, SeatDragDoesNotApplyDistanceLimits) {
  const VRPose before {.mX = 0, .mEyeY = -3, .mZ = -4};
  const auto after = DragInSeatView(Cam(), before, {30, -20});
  EXPECT_NEAR(Position(after).Length(), 5, 1e-4f);
}

TEST(KneeboardLayout, SeatDragIgnoresUnprojectablePose) {
  const VRPose before {.mX = 0, .mEyeY = 0, .mZ = 0.5f};
  EXPECT_EQ(DragInSeatView(Cam(), before, {30, -20}), before);
}

TEST(KneeboardLayout, CornersMatchTheRenderer) {
  const VRPose pose {
    .mX = 0.2f,
    .mEyeY = -0.5f,
    .mZ = -0.6f,
    .mRX = -1.1f,
    .mRY = 0.5f,
    .mRZ = 0.25f,
  };

  SHM::Config config {};
  // Gaze input focus writes to the real SHM ActiveConsumers block
  config.mVR.mEnableGazeInputFocus = false;
  SHM::LayerConfig layer {};
  layer.mLayerID = 1;
  layer.mVREnabled = true;
  layer.mVR.mPose = pose;
  layer.mVR.mPhysicalSize = {0.2f, 0.3f};

  TestableVRKneeboard kb;
  const auto layers = kb.GetLayers(config, {&layer, 1}, {});
  ASSERT_EQ(layers.size(), 1);
  const auto& rendered = layers.front().mRenderParameters.mKneeboardPose;
  const auto right = Vec3::Transform(Vec3::UnitX, rendered.mOrientation);
  const auto up = Vec3::Transform(Vec3::UnitY, rendered.mOrientation);

  const auto [tl, tr, br, bl] = GetCorners(pose, {0.2f, 0.3f});
  ExpectNear((tl + tr + br + bl) / 4, rendered.mPosition);
  ExpectNear(tr - tl, right * 0.2f);
  ExpectNear(br - bl, right * 0.2f);
  ExpectNear(tl - bl, up * 0.3f);
  ExpectNear(tr - br, up * 0.3f);
}

TEST(KneeboardLayout, DefaultPoseFacesThePilot) {
  const auto [tl, tr, br, bl] = GetCorners({}, {0.2f, 0.3f});
  const auto normal = (tr - tl).Cross(tl - bl);
  const auto center = (tl + tr + br + bl) / 4;
  EXPECT_GT(normal.Dot(-center), 0);
}

TEST(KneeboardLayout, TurnGrip) {
  const VRPose before {.mRZ = 0.25f};
  EXPECT_EQ(TurnTo(before, 0, 0.2f).mRY, 0);

  const auto left = TurnTo(before, -0.2f, 0.2f);
  EXPECT_NEAR(left.mRY, -std::numbers::pi_v<float> / 4, 1e-4f);
  EXPECT_EQ(left.mRX, before.mRX);
  EXPECT_EQ(left.mRZ, before.mRZ);
  EXPECT_EQ(Position(left), Position(before));

  // A grip on the center points nowhere
  EXPECT_EQ(TurnTo(before, 0, 0), before);
}

TEST(KneeboardLayout, DistanceLimits) {
  const VRPose before {};
  const auto direction = Position(before) / Position(before).Length();
  ExpectNear(Position(ChangeDistance(before, -5)), direction * 0.10f);
  ExpectNear(Position(ChangeDistance(before, 5)), direction * 3.00f);
  ExpectSameRotation(ChangeDistance(before, 5), before);

  // A kneeboard on the eyes has no line to move along: it goes forward
  const VRPose onEyes {.mX = 0, .mEyeY = 0, .mZ = 0};
  ExpectNear(Position(ChangeDistance(onEyes, 0)), {0, 0, -0.10f});
}

TEST(KneeboardLayout, AboveDrag) {
  const VRPose before {};
  const auto after = DragFromAbove(before, 0.1f, -0.2f);
  ExpectNear(Position(after), Position(before) + Vec3 {0.1f, 0, -0.2f});
  ExpectSameRotation(after, before);
}

TEST(KneeboardLayout, AboveDragLimitsDistanceWithoutChangingEyeLevel) {
  const VRPose before {};
  const auto farAway = DragFromAbove(before, 0, -5);
  EXPECT_EQ(farAway.mEyeY, before.mEyeY);
  EXPECT_NEAR(Position(farAway).Length(), 3.00f, 1e-4f);
  // Only the horizontal part is scaled
  EXPECT_NEAR(farAway.mX / farAway.mZ, before.mX / (before.mZ - 5), 1e-4f);

  const VRPose level {.mX = 0, .mEyeY = 0, .mZ = -0.2f};
  const auto closeUp = DragFromAbove(level, 0, 0.15f);
  EXPECT_EQ(closeUp.mEyeY, 0);
  ExpectNear(Position(closeUp), {0, 0, -0.10f});

  // Nothing left horizontally: keep the side it was on, else go forward
  const VRPose right {.mX = 0.2f, .mEyeY = 0, .mZ = 0};
  ExpectNear(Position(DragFromAbove(right, -0.2f, 0)), {0.10f, 0, 0});
  const VRPose onEyes {.mX = 0, .mEyeY = 0, .mZ = 0};
  const VRPose justOff = DragFromAbove(onEyes, 0.01f, 0);
  ExpectNear(Position(justOff), {0.10f, 0, 0});
  ExpectNear(Position(DragFromAbove(justOff, -justOff.mX, 0)), {0.10f, 0, 0});
  // Too small to have a length, from a pose with no side to keep
  const VRPose below {.mX = 0, .mEyeY = -0.05f, .mZ = 0};
  const auto forward = DragFromAbove(below, 1e-30f, 0);
  EXPECT_EQ(forward.mEyeY, below.mEyeY);
  ExpectNear(
    Position(forward), {0, -0.05f, -std::sqrt(0.01f - (0.05f * 0.05f))});

  // Eye level alone is at or past the limit
  for (const auto eyeY: {-3.0f, -4.0f}) {
    const VRPose low {.mX = 0.1f, .mEyeY = eyeY, .mZ = -0.4f};
    ExpectNear(Position(DragFromAbove(low, 0.1f, 0)), {0, eyeY, 0});
  }
}

TEST(KneeboardLayout, ZeroDeltaIsNotAnEdit) {
  for (const auto& before: {
         VRPose {},
         VRPose {.mX = 0.3f, .mEyeY = -0.55f, .mZ = -0.7f},
         VRPose {.mX = -0.17f, .mEyeY = -0.62f, .mZ = -0.42f},
         VRPose {.mX = 0.1f, .mEyeY = -0.2f, .mZ = -5},
         VRPose {.mX = 0, .mEyeY = 0, .mZ = -0.01f},
       }) {
    EXPECT_EQ(DragInSeatView(Cam(), before, {0, 0}), before);
    EXPECT_EQ(DragFromAbove(before, 0, 0), before);
  }
}

TEST(KneeboardLayout, SeatDragPastTheViewIsIgnored) {
  const VRPose before {};
  EXPECT_EQ(DragInSeatView(Cam(), before, {100000, 0}), before);
}

TEST(KneeboardLayout, CameraWithoutASize) {
  const VRPose before {};
  for (const auto width: {0.0f, -640.0f}) {
    const auto camera = SeatCamera::ForSize(width, 420);
    EXPECT_EQ(DragInSeatView(camera, before, {30, -20}), before);
    ExpectNear(GetDirection(camera, {30, -20}), {0, 0, -1});
  }
}

TEST(KneeboardLayout, NearlyLevelWithTheEyesDoesNotProject) {
  const auto pitch = 35 * std::numbers::pi_v<float> / 180;
  const Vec3 ahead {0, -std::sin(pitch), -std::cos(pitch)};
  EXPECT_FALSE(Project(Cam(), ahead * 0.04f));
  EXPECT_TRUE(Project(Cam(), ahead * 0.06f));
}

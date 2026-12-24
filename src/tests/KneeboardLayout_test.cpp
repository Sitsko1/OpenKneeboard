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

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

using namespace OpenKneeboard;
using namespace OpenKneeboard::KneeboardLayout;

namespace {

class TestableVRKneeboard : public VRKneeboard {
 public:
  using VRKneeboard::GetLayers;
};

constexpr Geometry2D::Size<float> PadSize {0.15f, 0.25f};

constexpr auto Cam = [] { return SeatCamera::ForWidth(640); };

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

TEST(KneeboardLayout, PageCornersAreTheKneeboardsCorners) {
  const std::array<Point, 4> corners {
    Point {10, 10}, Point {90, 20}, Point {110, 120}, Point {0, 100}};
  const auto page = PageProjection::ForCorners(corners, 300);
  ASSERT_TRUE(page);
  const std::array<Point, 4> projected {
    page->Project(0, 0),
    page->Project(1, 0),
    page->Project(1, 1),
    page->Project(0, 1)};
  for (std::size_t i = 0; i < 4; ++i) {
    EXPECT_NEAR(projected[i].mX, corners[i].mX, 1e-3f);
    EXPECT_NEAR(projected[i].mY, corners[i].mY, 1e-3f);
  }
}

TEST(KneeboardLayout, PageHasPerspective) {
  // A point halfway down a page that lies flat is where the seat view has it
  const auto at = [](const float x, const float z) {
    return *Project(Cam(), {x, -0.6f, z});
  };
  const std::array<Point, 4> corners {
    at(-0.1f, -0.7f), at(0.1f, -0.7f), at(0.1f, -0.4f), at(-0.1f, -0.4f)};
  const auto page = PageProjection::ForCorners(corners, 300);
  ASSERT_TRUE(page);
  const auto middle = page->Project(0.5f, 0.5f);
  EXPECT_NEAR(middle.mX, at(0, -0.55f).mX, 0.01f);
  EXPECT_NEAR(middle.mY, at(0, -0.55f).mY, 0.01f);
}

TEST(KneeboardLayout, NoPageFromBehindOrTooSmall) {
  const std::array<Point, 4> front {
    Point {0, 0}, Point {20, 0}, Point {20, 20}, Point {0, 20}};
  const std::array<Point, 4> back {
    Point {20, 0}, Point {0, 0}, Point {0, 20}, Point {20, 20}};
  const std::array<Point, 4> line {};
  EXPECT_TRUE(PageProjection::ForCorners(front, 300));
  EXPECT_FALSE(PageProjection::ForCorners(front, 500));
  EXPECT_FALSE(PageProjection::ForCorners(back, 300));
  EXPECT_FALSE(PageProjection::ForCorners(line, 0));
}

TEST(KneeboardLayout, SeatDragKeepsDistanceAndRotation) {
  const VRPose before {};
  const auto after = DragInSeatView(Cam(), before, PadSize, {30, -20});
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
  const auto after = DragInSeatView(Cam(), before, PadSize, {30, -20});
  EXPECT_NEAR(Position(after).Length(), 5, 1e-4f);
}

TEST(KneeboardLayout, SeatDragIgnoresUnprojectablePose) {
  const VRPose before {.mX = 0, .mEyeY = 0, .mZ = 0.5f};
  EXPECT_EQ(DragInSeatView(Cam(), before, PadSize, {30, -20}), before);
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

  // Eye level alone is at or past the limit: it can turn around the pilot, but
  // not go further out
  for (const auto eyeY: {-3.0f, -4.0f}) {
    const VRPose low {.mX = 0.1f, .mEyeY = eyeY, .mZ = -0.4f};
    const auto after = DragFromAbove(low, 0.1f, 0);
    EXPECT_EQ(after.mEyeY, eyeY);
    EXPECT_GT(after.mX, low.mX);
    EXPECT_NEAR(Position(after).Length(), Position(low).Length(), 1e-4f);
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
    EXPECT_EQ(DragInSeatView(Cam(), before, PadSize, {0, 0}), before);
    EXPECT_EQ(DragFromAbove(before, 0, 0), before);
  }
}

TEST(KneeboardLayout, SeatDragStopsAtTheEdge) {
  const VRPose before {};
  const auto cam = Cam();
  for (const auto delta: {
         Point {100000, 0},
         {-100000, 0},
         {0, 100000},
         {0, -100000},
         {500, 40},
         {-500, -400},
       }) {
    const auto after = DragInSeatView(cam, before, PadSize, delta);
    EXPECT_TRUE(ProjectKneeboard(cam, after, PadSize))
      << delta.mX << ", " << delta.mY;
    EXPECT_NE(after, before);
    EXPECT_NEAR(Position(after).Length(), Position(before).Length(), 1e-4f);
  }
  // Up to the edge, and it still follows the pointer along it
  const auto from = Project(cam, Position(before));
  const auto to =
    Project(cam, Position(DragInSeatView(cam, before, PadSize, {500, -40})));
  ASSERT_TRUE(from && to);
  EXPECT_NEAR(to->mX, 640, 3);
  EXPECT_NEAR(to->mY, from->mY - 40, 1);
}

TEST(KneeboardLayout, SeatDragsFromTheEdge) {
  for (const auto width: {640.0f, 523.5f, 813.9f, 278.0f}) {
    const auto height = width * SeatCamera::HeightPerWidth;
    const auto cam = SeatCamera::ForWidth(width);
    const auto drag = [&](const VRPose& pose, const Point delta) {
      const auto after = DragInSeatView(cam, pose, PadSize, delta);
      const auto from = Project(cam, Position(pose));
      const auto to = Project(cam, Position(after));
      if (!(from && to && ProjectKneeboard(cam, after, PadSize))) {
        ADD_FAILURE() << "gone, dragged by " << delta.mX << ", " << delta.mY;
        return pose;
      }
      EXPECT_NEAR(to->mX, std::clamp(from->mX + delta.mX, 0.0f, width), 3);
      EXPECT_NEAR(to->mY, std::clamp(from->mY + delta.mY, 0.0f, height), 3);
      return after;
    };
    for (int i = 0; i < 300; ++i) {
      VRPose start {.mRX = -0.5f};
      const auto position =
        GetDirection(
          cam,
          {width * (0.3f + (0.0013f * i)), height * (0.7f - (0.0012f * i))})
        * (0.8f + (0.007f * i));
      start.mX = position.x;
      start.mEyeY = position.y;
      start.mZ = position.z;
      for (const auto out:
           {Point {-5000, 0}, {5000, 0}, {0, -5000}, {0, 5000}}) {
        const auto edge = drag(start, out);
        // Along it, further out, and back in
        const Point along {out.mY == 0 ? 0.0f : 17.0f, out.mX == 0 ? 0 : 17.0f};
        drag(edge, along);
        drag(edge, {-along.mX, -along.mY});
        drag(edge, {out.mX / 1000, out.mY / 1000});
        drag(edge, {-out.mX / 200, -out.mY / 200});
      }
    }
  }
}

TEST(KneeboardLayout, KneeboardsAtTheEdgeStayInAResizedView) {
  // As the page sizes it, with a border of 1 around it
  const auto getCamera = [](const float width) {
    return SeatCamera::ForWidth(std::round(width) - 2);
  };
  int hidden = 0;
  for (float before = 280; before <= 816; before += 3.3f) {
    for (const auto out: {Point {-5000, 0}, {5000, 0}, {0, -5000}, {0, 5000}}) {
      const auto pose = DragInSeatView(getCamera(before), {}, PadSize, out);
      for (float after = 280; after <= 816; after += 7.7f) {
        hidden += !ProjectKneeboard(getCamera(after), pose, PadSize);
      }
    }
  }
  EXPECT_EQ(hidden, 0);
}

TEST(KneeboardLayout, SeatDragStopsBeforeACornerIsBehind) {
  const auto cam = Cam();
  // Large and near: lower in the drawing, its bottom is behind the camera
  const VRPose before {.mX = 0, .mEyeY = -0.2f, .mZ = -0.4f};
  constexpr Geometry2D::Size<float> size {0.2f, 0.5f};
  ASSERT_TRUE(ProjectKneeboard(cam, before, size));
  const auto after = DragInSeatView(cam, before, size, {0, -170});
  EXPECT_NE(after, before);
  EXPECT_TRUE(ProjectKneeboard(cam, after, size));
}

TEST(KneeboardLayout, CameraWithoutASize) {
  const VRPose before {};
  for (const auto width: {0.0f, -640.0f}) {
    const auto camera = SeatCamera::ForWidth(width);
    EXPECT_EQ(DragInSeatView(camera, before, PadSize, {30, -20}), before);
    ExpectNear(GetDirection(camera, {30, -20}), {0, 0, -1});
  }
}

TEST(KneeboardLayout, NearlyLevelWithTheEyesDoesNotProject) {
  const auto pitch = 35 * std::numbers::pi_v<float> / 180;
  const Vec3 ahead {0, -std::sin(pitch), -std::cos(pitch)};
  EXPECT_FALSE(Project(Cam(), ahead * 0.04f));
  EXPECT_TRUE(Project(Cam(), ahead * 0.06f));
}

TEST(KneeboardLayout, ContainsTheWholeDrawing) {
  const auto cam = Cam();
  EXPECT_TRUE(cam.Contains({0, 0}));
  EXPECT_TRUE(cam.Contains({639, 419}));
  EXPECT_FALSE(cam.Contains({641, 100}));
  EXPECT_FALSE(cam.Contains({100, 421}));
  EXPECT_FALSE(cam.Contains({-1, 100}));
}

TEST(KneeboardLayout, KneeboardsOutsideTheSeatView) {
  constexpr Geometry2D::Size<float> size {0.17f, 0.25f};
  const VRPose lap {.mX = -0.17f, .mEyeY = -0.62f, .mZ = -0.42f};
  const auto corners = ProjectKneeboard(Cam(), lap, size);
  ASSERT_TRUE(corners);
  EXPECT_LT(corners->at(0).mX, corners->at(1).mX);
  EXPECT_LT(corners->at(0).mY, corners->at(3).mY);

  EXPECT_FALSE(ProjectKneeboard(Cam(), {.mZ = 0.5f}, size)) << "behind";
  EXPECT_FALSE(ProjectKneeboard(Cam(), {.mX = 2, .mZ = -0.5f}, size))
    << "its center is to the right of the drawing";
  EXPECT_FALSE(
    ProjectKneeboard(Cam(), {.mEyeY = -0.5f, .mZ = -0.3f}, {0.1f, 3}))
    << "a corner is behind";
}

TEST(KneeboardLayout, DraggedCornerFollowsThePointer) {
  const auto cam = Cam();
  const VRPose pose {
    .mX = -0.17f,
    .mEyeY = -0.62f,
    .mZ = -0.42f,
    .mRX = -1.0f,
    .mRY = 0.2f,
    .mRZ = 0.1f,
  };
  constexpr Geometry2D::Size<float> size {0.17f, 0.25f};
  constexpr Point signs[] {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
  for (std::size_t i = 0; i < 4; ++i) {
    const auto before = ProjectKneeboard(cam, pose, size)->at(i);
    const Point delta {12 * signs[i].mX, 9 * signs[i].mY};
    const auto dragged = DragCorner(cam, pose, size, i, delta);
    EXPECT_GT(dragged.mHeight, size.mHeight) << i;
    const auto after = ProjectKneeboard(cam, pose, dragged)->at(i);
    EXPECT_NEAR(after.mX, before.mX + delta.mX, 0.05f) << i;
    EXPECT_NEAR(after.mY, before.mY + delta.mY, 0.05f) << i;
  }
}

TEST(KneeboardLayout, DraggedCornerLimits) {
  const auto cam = Cam();
  const VRPose pose {.mX = -0.17f, .mEyeY = -0.62f, .mZ = -0.42f, .mRX = -1};
  constexpr Geometry2D::Size<float> size {0.17f, 0.25f};
  EXPECT_EQ(DragCorner(cam, pose, size, 0, {}), size);
  const auto smallest = DragCorner(cam, pose, size, 0, {300, 300});
  EXPECT_FLOAT_EQ(smallest.mWidth, 0.01f);
  EXPECT_FLOAT_EQ(smallest.mHeight, 0.01f);
  // Seen from its edge, there's nothing to drag along
  const VRPose edge {.mZ = -0.5f, .mRY = std::numbers::pi_v<float> / 2};
  const auto same = DragCorner(cam, edge, size, 1, {5, 5});
  EXPECT_TRUE(std::isfinite(same.mWidth) && std::isfinite(same.mHeight));
  EXPECT_LE(same.mWidth, 3.0f);
}

TEST(KneeboardLayout, DraggedCornerStopsBeforeItIsBehind) {
  const auto cam = Cam();
  // Flat: when its far side grows, so does the side toward the pilot
  const VRPose pose {
    .mX = 0,
    .mEyeY = -0.4f,
    .mZ = -0.4f,
    .mRX = -std::numbers::pi_v<float> / 2,
  };
  constexpr Geometry2D::Size<float> size {0.2f, 0.3f};
  ASSERT_TRUE(ProjectKneeboard(cam, pose, size));
  const auto after = DragCorner(cam, pose, size, 1, {0, -110});
  EXPECT_GT(after.mHeight, size.mHeight);
  EXPECT_TRUE(ProjectKneeboard(cam, pose, after));
}

TEST(KneeboardLayout, StepsBringOutliersBackGradually) {
  const auto step = [](const VRPose& pose, const Step it) {
    return Position(StepFromAbove(pose, it));
  };
  const VRPose farAway {.mX = 0, .mEyeY = 0, .mZ = -10};
  ExpectNear(step(farAway, Step::Nearer), {0, 0, -9.99f});
  ExpectNear(step(farAway, Step::Down), {0, 0, -9.99f});
  ExpectNear(step(farAway, Step::Left), {-0.01f, 0, -10});
  ExpectNear(step(farAway, Step::Farther), {0, 0, -10});
  ExpectNear(step(farAway, Step::Up), {0, 0, -10});
  ExpectNear(
    Position(StepInSeatView(Cam(), farAway, PadSize, Step::Nearer)),
    {0, 0, -9.99f});

  const VRPose closeUp {.mX = 0, .mEyeY = 0, .mZ = -0.05f};
  ExpectNear(step(closeUp, Step::Farther), {0, 0, -0.06f});
  ExpectNear(step(closeUp, Step::Up), {0, 0, -0.06f});
  ExpectNear(step(closeUp, Step::Nearer), {0, 0, -0.05f});
  ExpectNear(step(closeUp, Step::Down), {0, 0, -0.05f});

  constexpr Geometry2D::Size<float> wide {5, 0.2f};
  const VRPose pose {.mX = 0, .mEyeY = -1, .mZ = -4};
  const auto resized = DragCorner(Cam(), pose, wide, 1, {-4, 0});
  EXPECT_LT(resized.mWidth, 5);
  EXPECT_GT(resized.mWidth, 4.5f);
}

TEST(KneeboardLayout, AboveShowsAtLeastEightyCentimeters) {
  const auto cam = AboveCamera::ForKneeboards(300, 420, {});
  EXPECT_GE(cam.Project({0, 0, -0.8f}).mY, 0);
  EXPECT_GE(cam.Project({-0.4f, 0, 0}).mX, 0);
  EXPECT_LE(cam.Project({0.4f, 0, 0}).mX, 300);
  EXPECT_LT(cam.Project({0, 0, -0.8f}).mY, cam.Project({}).mY)
    << "forward is up";
}

TEST(KneeboardLayout, AboveFitsEveryKneeboard) {
  constexpr Geometry2D::Size<float> size {0.17f, 0.25f};
  const std::vector corners {
    GetCorners({.mX = -0.17f, .mZ = -0.4f}, size),
    GetCorners({.mX = 1.5f, .mZ = -2.5f, .mRY = 1}, size),
    GetCorners({.mX = -0.3f, .mZ = 0.5f}, size),
  };
  const auto cam = AboveCamera::ForKneeboards(300, 420, corners);
  for (const auto& kneeboard: corners) {
    for (const auto& corner: kneeboard) {
      const auto p = cam.Project(corner);
      EXPECT_GE(p.mX, 0);
      EXPECT_LE(p.mX, 300);
      EXPECT_GE(p.mY, 0);
      EXPECT_LE(p.mY, 420);
    }
  }
}

TEST(KneeboardLayout, AboveWithoutASize) {
  EXPECT_EQ(AboveCamera::ForKneeboards(0, 0, {}).mScale, 0);
}

TEST(KneeboardLayout, SeatStepsAreOneCentimeterAtTheSameDistance) {
  const auto cam = Cam();
  const VRPose pose {.mX = -0.17f, .mEyeY = -0.62f, .mZ = -0.42f, .mRX = -1};
  const auto from = *Project(cam, Position(pose));
  const auto check = [&](Step step, Step back, Point direction) {
    const auto moved = StepInSeatView(cam, pose, PadSize, step);
    EXPECT_NEAR((Position(moved) - Position(pose)).Length(), 0.01f, 1e-4f);
    EXPECT_NEAR(Position(moved).Length(), Position(pose).Length(), 1e-4f);
    ExpectSameRotation(moved, pose);
    const auto to = *Project(cam, Position(moved));
    EXPECT_GT(
      ((to.mX - from.mX) * direction.mX) + ((to.mY - from.mY) * direction.mY),
      3);
    ExpectNear(
      Position(StepInSeatView(cam, moved, PadSize, back)), Position(pose));
  };
  check(Step::Left, Step::Right, {-1, 0});
  check(Step::Right, Step::Left, {1, 0});
  check(Step::Up, Step::Down, {0, -1});
  check(Step::Down, Step::Up, {0, 1});
}

TEST(KneeboardLayout, SeatStepsChangeDistance) {
  const VRPose pose {.mX = -0.17f, .mEyeY = -0.62f, .mZ = -0.42f};
  EXPECT_NEAR(
    Position(StepInSeatView(Cam(), pose, PadSize, Step::Farther)).Length(),
    Position(pose).Length() + 0.01f,
    1e-4f);
  EXPECT_NEAR(
    Position(StepInSeatView(Cam(), pose, PadSize, Step::Nearer)).Length(),
    Position(pose).Length() - 0.01f,
    1e-4f);
}

TEST(KneeboardLayout, SeatStepsStayInTheView) {
  const auto cam = Cam();
  for (const auto step: {Step::Left, Step::Right, Step::Up, Step::Down}) {
    VRPose pose {.mEyeY = -0.5f, .mZ = -0.5f};
    for (int i = 0; i < 1000; ++i) {
      pose = StepInSeatView(cam, pose, PadSize, step);
    }
    const auto p = Project(cam, Position(pose));
    ASSERT_TRUE(p);
    EXPECT_TRUE(cam.Contains(*p));
  }
}

TEST(KneeboardLayout, SeatStepsDoNotHideACorner) {
  const auto cam = Cam();
  const VRPose start {.mX = 0, .mEyeY = -0.3f, .mZ = -0.4f};
  constexpr Geometry2D::Size<float> size {0.2f, 0.5f};
  ASSERT_TRUE(ProjectKneeboard(cam, start, size));
  for (const auto step: {Step::Down, Step::Nearer}) {
    auto pose = start;
    for (int i = 0; i < 1000; ++i) {
      pose = StepInSeatView(cam, pose, size, step);
      ASSERT_TRUE(ProjectKneeboard(cam, pose, size)) << i;
    }
    EXPECT_NE(pose, start);
  }

  // Flat: when its far side grows, so does the side toward the pilot
  const VRPose flat {
    .mX = 0,
    .mEyeY = -0.4f,
    .mZ = -0.4f,
    .mRX = -std::numbers::pi_v<float> / 2,
  };
  auto grown = PadSize;
  for (int i = 0; i < 1000; ++i) {
    grown = StepSizeInSeatView(cam, flat, grown, Step::Up);
    ASSERT_TRUE(ProjectKneeboard(cam, flat, grown)) << i;
  }
  EXPECT_GT(grown.mHeight, PadSize.mHeight);

  // One that isn't in the view isn't held back
  const VRPose behind {.mX = 0, .mEyeY = 0, .mZ = 0.5f};
  EXPECT_NE(StepInSeatView(cam, behind, size, Step::Farther), behind);
  EXPECT_GT(
    StepSizeInSeatView(cam, behind, size, Step::Up).mHeight, size.mHeight);
}

TEST(KneeboardLayout, SeatStepsFromTheEyesDoNothing) {
  const auto pose =
    StepInSeatView(Cam(), {.mX = 0, .mEyeY = 0, .mZ = 0}, PadSize, Step::Left);
  ExpectNear(Position(pose), {});
}

TEST(KneeboardLayout, AboveSteps) {
  const VRPose pose {.mX = 0.1f, .mEyeY = -0.3f, .mZ = -0.4f};
  const auto step = [&](Step it) { return Position(StepFromAbove(pose, it)); };
  ExpectNear(step(Step::Left), {0.09f, -0.3f, -0.4f});
  ExpectNear(step(Step::Right), {0.11f, -0.3f, -0.4f});
  ExpectNear(step(Step::Up), {0.1f, -0.3f, -0.41f});
  ExpectNear(step(Step::Down), {0.1f, -0.3f, -0.39f});
  ExpectNear(step(Step::Farther), Position(ChangeDistance(pose, 0.01f)));
  ExpectNear(step(Step::Nearer), Position(ChangeDistance(pose, -0.01f)));
}

TEST(KneeboardLayout, SizeSteps) {
  using Size = Geometry2D::Size<float>;
  const auto check = [](Size from, Step step, Size to) {
    const auto size = StepSize(from, step);
    EXPECT_FLOAT_EQ(size.mWidth, to.mWidth);
    EXPECT_FLOAT_EQ(size.mHeight, to.mHeight);
  };
  check({0.17f, 0.25f}, Step::Right, {0.18f, 0.25f});
  check({0.17f, 0.25f}, Step::Left, {0.16f, 0.25f});
  check({0.17f, 0.25f}, Step::Up, {0.17f, 0.26f});
  check({0.17f, 0.25f}, Step::Down, {0.17f, 0.24f});
  check({0.015f, 0.25f}, Step::Left, {0.01f, 0.25f});
  check({0.17f, 0.25f}, Step::Farther, {0.17f, 0.25f});
}

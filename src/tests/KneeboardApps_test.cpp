// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/KneeboardApps.hpp>

#include <OpenKneeboard/config.hpp>

#include <gtest/gtest.h>

#include <cmath>
#include <format>

using namespace OpenKneeboard;

namespace {
const winrt::guid A {"11111111-1111-1111-1111-111111111111"};
const winrt::guid B {"22222222-2222-2222-2222-222222222222"};
const winrt::guid C {"33333333-3333-3333-3333-333333333333"};
const winrt::guid X {"44444444-4444-4444-4444-444444444444"};
const winrt::guid K1 {"aaaaaaaa-1111-1111-1111-111111111111"};
const winrt::guid K2 {"aaaaaaaa-2222-2222-2222-222222222222"};

ViewSettings Kneeboard(
  const winrt::guid& id,
  const IndependentViewVRSettings& vr = {}) {
  return {
    .mGuid = id,
    .mName = "K",
    .mVR = ViewVRSettings::Independent(vr),
  };
}

ViewSettings Mirror(const winrt::guid& id, const winrt::guid& of) {
  return {
    .mGuid = id,
    .mName = "M",
    .mVR = ViewVRSettings::HorizontalMirrorOf(of),
  };
}

Kneeboards With(
  std::vector<ViewSettings> views,
  std::vector<KneeboardAppList> lists = {}) {
  Kneeboards ret;
  ret.mViews.mViews = std::move(views);
  ret.mApps.mKneeboards = std::move(lists);
  return ret;
}

Guids List(const Kneeboards& k, const winrt::guid& kneeboard) {
  return GetAppList(k.mApps, kneeboard).mApps;
}

Guids Shown(
  const Kneeboards& k,
  const winrt::guid& kneeboard,
  const Guids& available) {
  return ResolveKneeboardApps(GetAppList(k.mApps, kneeboard), available);
}

nlohmann::json Tab(const winrt::guid& id, const char* title = "T") {
  return {
    {"ID", nlohmann::json(id)},
    {"Type", "SingleFile"},
    {"Title", title},
    {"Bookmarks", nlohmann::json::array({{{"Title", "page"}}})},
  };
}

float Distance(const VRPose& a, const VRPose& b) {
  return std::hypot(a.mX - b.mX, a.mEyeY - b.mEyeY, a.mZ - b.mZ);
}
}// namespace

TEST(KneeboardApps, NoEntryShowsEverythingInAppsOrder) {
  EXPECT_EQ(
    ResolveKneeboardApps(GetAppList({}, K1), {A, B, C}), (Guids {A, B, C}));
}

TEST(KneeboardApps, CycleShowsListFirst) {
  EXPECT_EQ(
    ResolveKneeboardApps({K1, true, {C}}, {A, B, C}), (Guids {C, A, B}));
}

TEST(KneeboardApps, ListKeepsItsOrderAndSkipsUnknown) {
  EXPECT_EQ(
    ResolveKneeboardApps({K1, false, {C, X, A}}, {A, B, C}), (Guids {C, A}));
}

TEST(KneeboardApps, TurningCycleOffKeepsWhatWasShown) {
  auto k = With({Kneeboard(K1)});
  SetCycleAllApps(k, K1, false, {A, B, C});
  EXPECT_FALSE(GetAppList(k.mApps, K1).mCycleAllApps);
  EXPECT_EQ(List(k, K1), (Guids {A, B, C}));

  k = With({Kneeboard(K1)}, {{K1, true, {C}}});
  SetCycleAllApps(k, K1, false, {A, B, C});
  EXPECT_EQ(List(k, K1), (Guids {C}));
  SetCycleAllApps(k, K1, true, {A, B, C});
  EXPECT_TRUE(GetAppList(k.mApps, K1).mCycleAllApps);
  EXPECT_EQ(List(k, K1), (Guids {C}));

  // Already off: an empty list isn't filled.
  k = With({Kneeboard(K1)}, {{K1, false, {}}});
  SetCycleAllApps(k, K1, false, {A, B, C});
  EXPECT_EQ(List(k, K1), Guids {});
}

TEST(KneeboardApps, AppsOnKneeboards) {
  const Guids available {A, B, C};
  EXPECT_TRUE(GetAppsOnKneeboards(With({}), available).empty());
  auto k = With({Kneeboard(K1)}, {{K1, false, {A, X}}});
  EXPECT_EQ(GetAppsOnKneeboards(k, available), (std::set {A}));
  k.mViews.mViews.push_back(Kneeboard(K2));
  EXPECT_EQ(GetAppsOnKneeboards(k, available), (std::set {A, B, C}));
  EXPECT_TRUE(
    GetAppsOnKneeboards(With({}, {{K1, false, {A}}}), available).empty());
}

TEST(KneeboardApps, DropMissingApps) {
  auto k = With(
    {Kneeboard(K1), Kneeboard(K2), Kneeboard(C)},
    {{K1, false, {A, X}}, {K2, false, {X}}, {C, false, {}}});
  k.mViews.mViews[0].mDefaultTabID = X;
  k.mViews.mViews[1].mDefaultTabID = A;
  DropMissingApps(k, {A, B});
  EXPECT_EQ(List(k, K1), (Guids {A}));
  EXPECT_FALSE(GetAppList(k.mApps, K1).mCycleAllApps);
  EXPECT_EQ(List(k, K2), Guids {});
  EXPECT_TRUE(GetAppList(k.mApps, K2).mCycleAllApps);
  EXPECT_FALSE(GetAppList(k.mApps, C).mCycleAllApps);
  EXPECT_EQ(k.mViews.mViews[0].mDefaultTabID, winrt::guid {});
  EXPECT_EQ(k.mViews.mViews[1].mDefaultTabID, A);
}

TEST(KneeboardApps, DropDeletedApps) {
  // X was removed for good, B was removed but is kept
  const auto before = [] {
    auto k = With(
      {Kneeboard(K1), Kneeboard(K2)},
      {{K1, false, {X, A, B}}, {K2, false, {X}}, {C, false, {B}}});
    k.mApps.mRemovedApps = {Tab(B)};
    return k;
  }();

  auto k = before;
  DropDeletedApps(k.mApps, nlohmann::json::array({Tab(A)}));
  EXPECT_EQ(List(k, K1), (Guids {A, B}));
  EXPECT_FALSE(GetAppList(k.mApps, K1).mCycleAllApps);
  // Or it would show "No apps"
  EXPECT_EQ(List(k, K2), Guids {});
  EXPECT_TRUE(GetAppList(k.mApps, K2).mCycleAllApps);
  // Nothing was deleted from this one
  EXPECT_EQ(List(k, C), (Guids {B}));
  EXPECT_FALSE(GetAppList(k.mApps, C).mCycleAllApps);

  // An app that can't be loaded isn't a deleted one
  auto broken = Tab(X);
  broken["Type"] = "FromANewerVersion";
  k = before;
  DropDeletedApps(k.mApps, nlohmann::json::array({Tab(A), broken}));
  EXPECT_EQ(k, before);
  // The apps aren't known
  DropDeletedApps(k.mApps, nullptr);
  EXPECT_EQ(k, before);
  // Which app was this?
  auto damaged = Tab(X);
  damaged["ID"] = "nonsense";
  DropDeletedApps(k.mApps, nlohmann::json::array({Tab(A), damaged}));
  EXPECT_EQ(k, before);
}

// Or the next save would stop it from following the default profile's
TEST(KneeboardApps, DropDeletedAppsKeepsInheritedKneeboards) {
  const auto defaultTabs = nlohmann::json::array({Tab(A), Tab(B)});
  auto defaults = With({Kneeboard(K1)}, {{K1, false, {X, A}}});
  defaults.mViews.mViews[0].mDefaultTabID = B;
  DropDeletedApps(defaults.mApps, defaultTabs);
  ASSERT_EQ(List(defaults, K1), (Guids {A}));

  // It has its own apps, without the one that the kneeboard opens with
  auto profile = defaults;
  DropDeletedApps(profile.mApps, nlohmann::json::array({Tab(A)}));
  EXPECT_EQ(profile.mViews, defaults.mViews);

  // The lists are only inherited along with the apps
  profile = defaults;
  DropDeletedApps(profile.mApps, defaultTabs);
  EXPECT_FALSE(ShouldSaveKneeboardApps(
    false, profile.mApps, defaults.mApps, defaultTabs, defaultTabs));
}

TEST(KneeboardApps, PlaceApp) {
  auto k = With({Kneeboard(K1), Kneeboard(K2)}, {{K1, false, {A, B}}});
  // Insert
  PlaceApp(k, C, std::nullopt, K1, 1);
  EXPECT_EQ(List(k, K1), (Guids {A, C, B}));
  // Move to a kneeboard without an entry
  PlaceApp(k, C, K1, K2, 0);
  EXPECT_EQ(List(k, K1), (Guids {A, B}));
  EXPECT_EQ(List(k, K2), (Guids {C}));

  k = With({Kneeboard(K1)}, {{K1, false, {A, B, C}}});
  PlaceApp(k, C, K1, K1, 0);
  EXPECT_EQ(List(k, K1), (Guids {C, A, B}));
  // Already there: moved, not duplicated
  PlaceApp(k, C, std::nullopt, K1, 1);
  EXPECT_EQ(List(k, K1), (Guids {A, C, B}));
  // Index past the end appends
  PlaceApp(k, A, std::nullopt, K1, 99);
  EXPECT_EQ(List(k, K1), (Guids {C, B, A}));
}

TEST(KneeboardApps, RemoveApp) {
  auto k = With(
    {Kneeboard(K1), Kneeboard(K2)}, {{K1, false, {A, B}}, {K2, false, {B}}});
  k.mViews.mViews[0].mDefaultTabID = B;
  k.mApps.mRemovedApps = {Tab(B), Tab(C)};
  RemoveAppFromKneeboards(k, B);
  EXPECT_EQ(List(k, K1), (Guids {A}));
  EXPECT_EQ(List(k, K2), Guids {});
  EXPECT_FALSE(GetAppList(k.mApps, K2).mCycleAllApps);
  EXPECT_EQ(k.mViews.mViews[0].mDefaultTabID, winrt::guid {});
  EXPECT_EQ(k.mApps.mRemovedApps, (std::vector {Tab(C)}));
}

TEST(KneeboardApps, KeptAppGoesBackToItsPlaces) {
  auto k = With(
    {Kneeboard(K1), Kneeboard(K2)}, {{K1, false, {A, B}}, {K2, false, {B}}});
  k.mViews.mViews[0].mDefaultTabID = B;

  KeepRemovedApp(k, Tab(B));
  KeepRemovedApp(k, Tab(B));
  EXPECT_EQ(k.mApps.mRemovedApps.size(), 1);
  EXPECT_EQ(Shown(k, K1, {A}), (Guids {A}));
  EXPECT_EQ(Shown(k, K2, {A}), Guids {});

  EXPECT_EQ(TakeRemovedApp(k, B), Tab(B));
  EXPECT_EQ(Shown(k, K1, {A, B}), (Guids {A, B}));
  EXPECT_EQ(Shown(k, K2, {A, B}), (Guids {B}));
  EXPECT_EQ(k.mViews.mViews[0].mDefaultTabID, B);
  EXPECT_EQ(TakeRemovedApp(k, B), std::nullopt);
}

TEST(KneeboardApps, KeepingADifferentAppWithTheSameIDLosesNeither) {
  auto k = With({Kneeboard(K1)}, {{K1, false, {B}}});
  KeepRemovedApp(k, Tab(B, "old"));
  KeepRemovedApp(k, Tab(B, "new"));
  ASSERT_EQ(k.mApps.mRemovedApps.size(), 2);
  auto old = k.mApps.mRemovedApps[0];
  EXPECT_NE(GetSavedAppID(old), B);
  EXPECT_NE(GetSavedAppID(old), winrt::guid {});
  old["ID"] = Tab(B)["ID"];
  EXPECT_EQ(old, Tab(B, "old"));
  // The latest one has the places
  EXPECT_EQ(TakeRemovedApp(k, B), Tab(B, "new"));
}

TEST(KneeboardApps, RemovedAppsAreSeparatedFromTheProfiles) {
  auto k = With({Kneeboard(K1)}, {{K1, false, {A, B, C}}});
  k.mApps.mRemovedApps = {Tab(A), Tab(B, "own"), Tab(C)};
  SeparateRemovedApps(k, nlohmann::json::array({Tab(A), Tab(B, "default")}));
  ASSERT_EQ(k.mApps.mRemovedApps.size(), 2);
  auto own = k.mApps.mRemovedApps[0];
  EXPECT_NE(GetSavedAppID(own), B);
  EXPECT_NE(GetSavedAppID(own), winrt::guid {});
  own["ID"] = Tab(B)["ID"];
  EXPECT_EQ(own, Tab(B, "own"));
  EXPECT_EQ(k.mApps.mRemovedApps[1], Tab(C));
  EXPECT_EQ(List(k, K1), (Guids {A, B, C}));

  const auto before = k.mApps;
  SeparateRemovedApps(k, nullptr);
  EXPECT_EQ(k.mApps, before);
}

TEST(KneeboardApps, AppToRestore) {
  const auto tabs = nlohmann::json::array({Tab(A), Tab(B, "live")});
  EXPECT_EQ(GetAppToRestore(Tab(C), tabs), Tab(C));
  EXPECT_EQ(GetAppToRestore(Tab(A), tabs), std::nullopt);
  auto own = GetAppToRestore(Tab(B, "kept"), tabs);
  ASSERT_TRUE(own);
  EXPECT_NE(GetSavedAppID(*own), B);
  (*own)["ID"] = Tab(B)["ID"];
  EXPECT_EQ(*own, Tab(B, "kept"));
}

TEST(KneeboardApps, SavedAppTitle) {
  EXPECT_EQ(GetSavedAppTitle({{"Title", "Map"}}), "Map");
  for (const nlohmann::json& it: {
         nlohmann::json {{"Title", 3}},
         nlohmann::json {{"Title", nullptr}},
         nlohmann::json {{"Title", ""}},
         nlohmann::json::object(),
         nlohmann::json("text"),
         nlohmann::json(),
       }) {
    EXPECT_EQ(GetSavedAppTitle(it), "Untitled");
  }
}

TEST(KneeboardApps, RemovedPluginApps) {
  auto map = Tab(A);
  map["Settings"] = {{"PluginTabTypeID", "map;tab"}};
  auto log = Tab(B);
  log["Settings"] = {{"PluginTabTypeID", "log;tab"}};
  KneeboardAppsSettings apps {.mRemovedApps = {map, log, Tab(C), "text"}};
  EXPECT_EQ(
    GetRemovedPluginApps(apps, {"map;tab", "map;other"}), (std::vector {map}));
  EXPECT_TRUE(GetRemovedPluginApps(apps, {}).empty());
}

TEST(KneeboardApps, MalformedRemovedAppIsIgnored) {
  auto k = With({});
  k.mApps.mRemovedApps = {{{"ID", "nonsense"}}, {{"ID", 3}}, "text"};
  EXPECT_EQ(TakeRemovedApp(k, A), std::nullopt);
  DropMissingApps(k, {A});
  RemoveAppFromKneeboards(k, A);
  SeparateRemovedApps(k, nlohmann::json::array({Tab(A), {{"ID", 3}}}));
  EXPECT_EQ(k.mApps.mRemovedApps.size(), 3);
}

TEST(KneeboardApps, DropMissingKeepsPlacesOfKeptApps) {
  auto k = With({Kneeboard(K1)}, {{K1, false, {B}}});
  k.mViews.mViews[0].mDefaultTabID = B;
  KeepRemovedApp(k, Tab(B));
  DropMissingApps(k, {C});
  EXPECT_EQ(List(k, K1), (Guids {B}));
  EXPECT_TRUE(GetAppList(k.mApps, K1).mCycleAllApps);
  EXPECT_EQ(k.mViews.mViews[0].mDefaultTabID, B);
}

TEST(KneeboardApps, ActiveIndex) {
  EXPECT_EQ(ClampActiveKneeboard(0, 0), std::nullopt);
  EXPECT_EQ(ClampActiveKneeboard(3, 2), 1);
  EXPECT_EQ(ClampActiveKneeboard(1, 2), 1);
}

TEST(KneeboardApps, AddSixteen) {
  auto k = With({});
  for (int i = 1; i <= MaxViewCount; ++i) {
    const auto id = AddKneeboard(k);
    ASSERT_TRUE(id) << i;
    const auto& view = k.mViews.mViews.back();
    EXPECT_EQ(view.mGuid, *id);
    EXPECT_EQ(view.mName, std::format("Kneeboard {}", i));
    EXPECT_FALSE(GetAppList(k.mApps, *id).mCycleAllApps);
    EXPECT_TRUE(List(k, *id).empty());
  }
  EXPECT_EQ(AddKneeboard(k), std::nullopt);
  const auto& views = k.mViews.mViews;
  ASSERT_EQ(views.size(), MaxViewCount);
  EXPECT_EQ(ResolvePose(views[0], views), VRPose {});
  EXPECT_EQ(ResolvePose(views[1], views), VRPose {}.GetHorizontalMirror());

  for (std::size_t i = 0; i < views.size(); ++i) {
    const auto p = ResolvePose(views[i], views).value();
    for (std::size_t j = i + 1; j < views.size(); ++j) {
      EXPECT_GE(Distance(p, ResolvePose(views[j], views).value()), 0.10f);
    }
    // Rotated around X, then Y
    const auto nx = std::cos(p.mRX) * std::sin(p.mRY);
    const auto ny = -std::sin(p.mRX);
    const auto nz = std::cos(p.mRX) * std::cos(p.mRY);
    EXPECT_GT(
      -(nx * p.mX + ny * p.mEyeY + nz * p.mZ),
      0.3f * std::hypot(p.mX, p.mEyeY, p.mZ))
      << i;
  }
}

TEST(KneeboardApps, AddUsesTheFirstFreeName) {
  auto k = With({});
  AddKneeboard(k);
  AddKneeboard(k);
  k.mViews.mViews[0].mName = "Map";
  AddKneeboard(k);
  EXPECT_EQ(k.mViews.mViews.back().mName, "Kneeboard 1");
}

TEST(KneeboardApps, AddWithAName) {
  auto k = With({});
  AddKneeboard(k, "Left knee");
  EXPECT_EQ(k.mViews.mViews.back().mName, "Left knee");
  EXPECT_EQ(GetNewKneeboardName(k.mViews), "Kneeboard 1");
}

TEST(KneeboardApps, AddAvoidsAMirror) {
  auto k = With({Kneeboard(K1), Mirror(K2, K1)});
  ASSERT_TRUE(AddKneeboard(k));
  const auto& views = k.mViews.mViews;
  EXPECT_FLOAT_EQ(ResolvePose(views.back(), views).value().mX, 0.50f);
}

TEST(KneeboardApps, DeleteSourceKeepsMirrors) {
  IndependentViewVRSettings source;
  source.mPose.mX = 0.2f;
  source.mPose.mRY = 0.3f;
  source.mMaximumPhysicalSize = {0.3f, 0.4f};
  source.mZoomScale = 3.0f;
  source.mOpacity.mNormal = 0.5f;
  // K1: source; K2: M1; C: M2
  auto k = With(
    {Kneeboard(K1, source), Mirror(K2, K1), Mirror(C, K2)},
    {{K1, false, {A}}, {K2, false, {B}}});
  k.mViews.mViews[1].mVR.mEnabled = false;
  const auto original = k;

  DeleteKneeboard(k, K1);
  ASSERT_EQ(k.mViews.mViews.size(), 2);
  EXPECT_EQ(k.mApps.mKneeboards.size(), 1);
  EXPECT_EQ(List(k, K2), (Guids {B}));
  const auto& m1 = k.mViews.mViews[0].mVR;
  ASSERT_EQ(m1.GetType(), ViewVRSettings::Type::Independent);
  EXPECT_FALSE(m1.mEnabled);
  auto expected = source;
  expected.mPose = source.mPose.GetHorizontalMirror();
  EXPECT_FLOAT_EQ(expected.mPose.mX, -0.2f);
  EXPECT_FLOAT_EQ(expected.mPose.mRY, -0.3f);
  EXPECT_EQ(m1.GetIndependentSettings(), expected);
  EXPECT_EQ(k.mViews.mViews[1].mVR, ViewVRSettings::HorizontalMirrorOf(K2));
  EXPECT_EQ(
    ResolvePose(k.mViews.mViews[1], k.mViews.mViews),
    ResolvePose(original.mViews.mViews[2], original.mViews.mViews));

  k = original;
  DeleteKneeboard(k, K2);
  ASSERT_EQ(k.mViews.mViews.size(), 2);
  const auto& m2 = k.mViews.mViews[1].mVR;
  ASSERT_EQ(m2.GetType(), ViewVRSettings::Type::Independent);
  EXPECT_EQ(m2.GetIndependentSettings(), source);
  EXPECT_TRUE(m2.mEnabled);
}

TEST(KneeboardApps, BrokenMirrorsDoNotCrash) {
  auto k = With({
    Mirror(A, A),
    Mirror(B, C),
    Mirror(C, B),
    Mirror(K1, X),
  });
  for (const auto& view: k.mViews.mViews) {
    EXPECT_EQ(ResolvePose(view, k.mViews.mViews), std::nullopt);
  }
  ASSERT_TRUE(AddKneeboard(k));
  DeleteKneeboard(k, A);
  DeleteKneeboard(k, B);
  ASSERT_EQ(k.mViews.mViews.size(), 3);
  // C mirrored the deleted one, so it can't keep a position.
  EXPECT_EQ(
    k.mViews.mViews[0].mVR.GetIndependentSettings(),
    IndependentViewVRSettings {});
  EXPECT_EQ(k.mViews.mViews[1].mVR, ViewVRSettings::HorizontalMirrorOf(X));
}

TEST(KneeboardApps, Inheritance) {
  const auto tabsA = nlohmann::json::array({Tab(A)});
  const auto tabsB = nlohmann::json::array({Tab(B)});
  EXPECT_TRUE(ShouldInheritKneeboardApps(false, tabsA, tabsA));
  EXPECT_FALSE(ShouldInheritKneeboardApps(false, tabsB, tabsA));
  EXPECT_FALSE(ShouldInheritKneeboardApps(true, tabsA, tabsA));
}

TEST(KneeboardApps, TurningCycleOffNeverBlanksTheKneeboard) {
  // X is unknown and B's settings are kept, so neither can be shown
  auto k = With({Kneeboard(K1)}, {{K1, true, {X, B}}});
  KeepRemovedApp(k, Tab(B));
  SetCycleAllApps(k, K1, false, {A, C});
  EXPECT_EQ(List(k, K1), (Guids {X, B, A, C}));
  EXPECT_EQ(Shown(k, K1, {A, C}), (Guids {A, C}));
  EXPECT_EQ(Shown(k, K1, {A, B, C}), (Guids {B, A, C}));
}

// The ID passed in may live in the data being edited
TEST(KneeboardApps, DeleteByAReferenceToItsOwnID) {
  auto k =
    With({Kneeboard(K1), Kneeboard(K2)}, {{K1, false, {A}}, {K2, false, {B}}});
  DeleteKneeboard(k, k.mViews.mViews[0].mGuid);
  ASSERT_EQ(k.mViews.mViews.size(), 1);
  EXPECT_EQ(k.mViews.mViews[0].mGuid, K2);
  EXPECT_EQ(List(k, K2), (Guids {B}));
}

TEST(KneeboardApps, RemoveByAReferenceIntoAList) {
  auto k = With(
    {Kneeboard(K1), Kneeboard(K2)}, {{K1, false, {A, B}}, {K2, false, {A}}});
  RemoveAppFromKneeboards(k, k.mApps.mKneeboards[0].mApps[0]);
  EXPECT_EQ(List(k, K1), (Guids {B}));
  EXPECT_EQ(List(k, K2), Guids {});
}

TEST(KneeboardApps, PlaceByAReferenceIntoAList) {
  auto k = With({Kneeboard(K1), Kneeboard(K2)}, {{K1, false, {A, B}}});
  PlaceApp(k, k.mApps.mKneeboards[0].mApps[0], K1, K2, 0);
  EXPECT_EQ(List(k, K1), (Guids {B}));
  EXPECT_EQ(List(k, K2), (Guids {A}));
}

TEST(KneeboardApps, DefaultProfileSavesOnlyWhenThereIsSomethingToSay) {
  const auto tabs = nlohmann::json::array({Tab(A)});
  EXPECT_FALSE(ShouldSaveKneeboardApps(true, {}, {}, tabs, {}));
  EXPECT_TRUE(ShouldSaveKneeboardApps(
    true, {.mKneeboards = {{.mID = K1}}}, {}, tabs, {}));
  EXPECT_TRUE(
    ShouldSaveKneeboardApps(true, {.mRemovedApps = {Tab(B)}}, {}, tabs, {}));
}

TEST(KneeboardApps, SharingProfileGetsNoFileOfItsOwn) {
  const KneeboardAppsSettings lists {.mKneeboards = {{K1, false, {A}}}};
  const auto tabs = nlohmann::json::array({Tab(A)});
  const auto otherTabs = nlohmann::json::array({Tab(B)});
  EXPECT_FALSE(ShouldSaveKneeboardApps(false, lists, lists, tabs, tabs));
  EXPECT_TRUE(ShouldSaveKneeboardApps(false, {}, lists, tabs, tabs));
  // Its own apps: the file is what keeps it from looking like it has no lists
  EXPECT_TRUE(ShouldSaveKneeboardApps(false, lists, lists, otherTabs, tabs));
}

TEST(KneeboardApps, SavedChangesKeepTheAppBeingShown) {
  EXPECT_TRUE(ShouldShowDefaultApp(A, std::nullopt, false)) << "new kneeboard";
  EXPECT_FALSE(ShouldShowDefaultApp(A, A, true)) << "moved";
  EXPECT_TRUE(ShouldShowDefaultApp(B, A, true)) << "new default app";
  EXPECT_TRUE(ShouldShowDefaultApp(A, A, false)) << "shown app was removed";
  EXPECT_FALSE(ShouldShowDefaultApp({}, A, false)) << "no default app";
}

TEST(KneeboardApps, ReorderKeepsHiddenAppsInPlace) {
  // X is a removed app
  auto k = With({Kneeboard(K1)}, {{K1, false, {A, X, B, C}}});
  ReorderApps(k, K1, {C, A, B});
  EXPECT_EQ(List(k, K1), (Guids {C, X, A, B}));

  // C was added and B taken off since the order was read
  k = With({Kneeboard(K1)}, {{K1, false, {A, C, X}}});
  ReorderApps(k, K1, {X, B, A});
  EXPECT_EQ(List(k, K1), (Guids {X, C, A}));

  // A hand-edited file can have the same app twice
  k = With({Kneeboard(K1)}, {{K1, false, {A, B, A}}});
  ReorderApps(k, K1, {B, A});
  EXPECT_EQ(List(k, K1), (Guids {B, A}));
}

TEST(KneeboardApps, TakeAppOffOneKneeboard) {
  auto k = With(
    {Kneeboard(K1), Kneeboard(K2)}, {{K1, false, {A, B}}, {K2, false, {A}}});
  TakeAppOff(k, K1, k.mApps.mKneeboards[0].mApps[0]);
  EXPECT_EQ(List(k, K1), (Guids {B}));
  EXPECT_EQ(List(k, K2), (Guids {A}));
}

TEST(KneeboardApps, TakeAllAppsOffOneKneeboard) {
  auto k = With(
    {Kneeboard(K1), Kneeboard(K2)}, {{K1, false, {A, B}}, {K2, true, {A}}});
  KeepRemovedApp(k, Tab(B));
  const auto removed = k.mApps.mRemovedApps;

  TakeAllAppsOff(k, K1);
  EXPECT_EQ(List(k, K1), Guids {});
  EXPECT_EQ(Shown(k, K1, {A, C}), Guids {});
  // The other kneeboard, and the settings of removed apps, stay
  EXPECT_EQ(List(k, K2), (Guids {A}));
  EXPECT_EQ(k.mApps.mRemovedApps, removed);

  // Cycling isn't turned off
  TakeAllAppsOff(k, K2);
  EXPECT_EQ(List(k, K2), Guids {});
  EXPECT_EQ(Shown(k, K2, {A, C}), (Guids {A, C}));
}

TEST(KneeboardApps, RestoreDeletedKneeboard) {
  IndependentViewVRSettings source;
  source.mPose.mX = 0.2f;
  source.mZoomScale = 3.0f;
  auto k = With(
    {Kneeboard(X), Kneeboard(K1, source), Mirror(K2, K1), Mirror(C, K1)},
    {{K1, false, {B, A}}, {K2, false, {B}}});
  k.mViews.mViews[1].mDefaultTabID = A;
  k.mViews.mViews[1].mVR.mEnabled = false;
  const auto before = k;

  DeleteKneeboard(k, K1);
  auto undone = k;
  EXPECT_TRUE(RestoreKneeboard(undone, before, K1, {A, B}));
  EXPECT_EQ(undone.mViews, before.mViews);
  EXPECT_EQ(GetAppList(undone.mApps, K1), GetAppList(before.mApps, K1));
  EXPECT_EQ(List(undone, K2), (Guids {B}));

  // Other changes since stay
  auto& views = k.mViews.mViews;
  views[0].mName = "Renamed";
  auto moved = views[2].mVR.GetIndependentSettings();
  moved.mPose.mX = 0.5f;
  views[2].mVR.SetIndependentSettings(moved);
  views[1].mVR.mEnabled = false;
  EXPECT_TRUE(RestoreKneeboard(k, before, K1, {A, B}));
  ASSERT_EQ(views.size(), 4);
  EXPECT_EQ(views[0].mName, "Renamed");
  EXPECT_EQ(views[1], before.mViews.mViews[1]);
  EXPECT_EQ(views[2].mVR.GetType(), ViewVRSettings::Type::HorizontalMirror);
  EXPECT_FALSE(views[2].mVR.mEnabled);
  EXPECT_EQ(views[3].mVR.GetIndependentSettings(), moved);
}

TEST(KneeboardApps, RestoringTwiceOrWithoutRoomDoesNothing) {
  auto k = With({Kneeboard(K1)}, {{K1, false, {A}}});
  const auto before = k;
  EXPECT_FALSE(RestoreKneeboard(k, before, K1, {A, B}));
  EXPECT_EQ(k.mViews, before.mViews);
  EXPECT_FALSE(RestoreKneeboard(k, before, X, {A, B})) << "never existed";

  DeleteKneeboard(k, K1);
  while (AddKneeboard(k)) {}
  const auto full = k;
  EXPECT_FALSE(RestoreKneeboard(k, before, K1, {A, B}));
  EXPECT_EQ(k.mViews, full.mViews);
}

// A hand-edited file can have more than the limit
TEST(KneeboardApps, RestoreGoesBackToAsManyAsThereWere) {
  std::vector<ViewSettings> views;
  for (std::size_t i = 0; i < MaxViewCount + 1; ++i) {
    views.push_back(Kneeboard(random_guid()));
  }
  auto k = With(views);
  const auto before = k;
  const auto id = views.front().mGuid;
  DeleteKneeboard(k, id);
  EXPECT_TRUE(RestoreKneeboard(k, before, id, {A, B}));
  EXPECT_EQ(k.mViews, before.mViews);
}

TEST(KneeboardApps, RestoredKneeboardWithoutAListHasNone) {
  auto k = With({Kneeboard(K1)});
  const auto before = k;
  DeleteKneeboard(k, K1);
  EXPECT_TRUE(RestoreKneeboard(k, before, K1, {A, B}));
  EXPECT_TRUE(k.mApps.mKneeboards.empty());
}

TEST(KneeboardApps, RestoreDropsAppsDeletedSince) {
  auto k = With(
    {Kneeboard(K1), Kneeboard(K2)}, {{K1, false, {A, X}}, {K2, false, {X}}});
  k.mViews.mViews[0].mDefaultTabID = X;
  const auto before = k;
  DeleteKneeboard(k, K1);
  EXPECT_TRUE(RestoreKneeboard(k, before, K1, {A, B}));
  EXPECT_EQ(List(k, K1), (Guids {A}));
  EXPECT_FALSE(GetAppList(k.mApps, K1).mCycleAllApps);
  EXPECT_EQ(k.mViews.mViews[0].mDefaultTabID, winrt::guid {});
  EXPECT_EQ(List(k, K2), (Guids {X})) << "only the restored kneeboard changes";
}

TEST(KneeboardApps, RestoreKeepsPlacesOfKeptApps) {
  auto k = With({Kneeboard(K1)}, {{K1, false, {B, A}}});
  k.mViews.mViews[0].mDefaultTabID = B;
  const auto before = k;
  DeleteKneeboard(k, K1);
  KeepRemovedApp(k, Tab(B));
  EXPECT_TRUE(RestoreKneeboard(k, before, K1, {A}));
  EXPECT_EQ(List(k, K1), (Guids {B, A}));
  EXPECT_FALSE(GetAppList(k.mApps, K1).mCycleAllApps);
  EXPECT_EQ(k.mViews.mViews[0].mDefaultTabID, B);
  EXPECT_EQ(k.mApps.mRemovedApps.size(), 1);
}

TEST(KneeboardApps, RestoreIsNotBlankWhenAllItsAppsAreGone) {
  auto k = With({Kneeboard(K1)}, {{K1, false, {A, X}}});
  const auto before = k;
  DeleteKneeboard(k, K1);
  EXPECT_TRUE(RestoreKneeboard(k, before, K1, {B}));
  EXPECT_EQ(List(k, K1), Guids {});
  EXPECT_EQ(Shown(k, K1, {B}), (Guids {B}));
}

TEST(KneeboardApps, StopMirroringKeepsThePosition) {
  IndependentViewVRSettings source;
  source.mPose.mX = 0.2f;
  source.mZoomScale = 3.0f;
  auto k = With({Kneeboard(K1, source), Mirror(K2, K1), Mirror(C, X)});
  k.mViews.mViews[1].mVR.mEnabled = false;
  StopMirroring(k, K2);
  source.mPose = source.mPose.GetHorizontalMirror();
  EXPECT_EQ(k.mViews.mViews[1].mVR.GetIndependentSettings(), source);
  EXPECT_FALSE(k.mViews.mViews[1].mVR.mEnabled);
  // Its source is gone
  StopMirroring(k, C);
  EXPECT_EQ(
    k.mViews.mViews[2].mVR.GetIndependentSettings(),
    IndependentViewVRSettings {});
}

TEST(KneeboardApps, PlaceAppBeforeAnother) {
  // X is on K1, but not shown
  const Guids available {A, B, C};
  const auto start = With(
    {Kneeboard(K1), Kneeboard(K2)}, {{K1, false, {A, X, B}}, {K2, false, {C}}});

  auto k = start;
  EXPECT_TRUE(PlaceAppBefore(k, C, std::nullopt, K1, B, available));
  EXPECT_EQ(List(k, K1), (Guids {A, X, C, B}));
  EXPECT_EQ(List(k, K2), Guids {C}) << "from the list of all apps, it's added";

  k = start;
  EXPECT_TRUE(PlaceAppBefore(k, C, K2, K1, std::nullopt, available));
  EXPECT_EQ(List(k, K1), (Guids {A, X, B, C}));
  EXPECT_EQ(List(k, K2), Guids {}) << "from another kneeboard, it's moved";

  k = start;
  EXPECT_TRUE(PlaceAppBefore(k, B, K1, K1, A, available));
  EXPECT_EQ(List(k, K1), (Guids {B, A, X}));
  EXPECT_TRUE(PlaceAppBefore(k, B, K1, K1, std::nullopt, available));
  EXPECT_EQ(List(k, K1), (Guids {A, X, B}));
  EXPECT_TRUE(PlaceAppBefore(k, A, K1, K1, A, available));
  EXPECT_EQ(List(k, K1), (Guids {A, X, B})) << "dropped on itself";
  EXPECT_TRUE(PlaceAppBefore(k, A, std::nullopt, K1, C, available));
  EXPECT_EQ(List(k, K1), (Guids {X, B, A})) << "C isn't there";
}

TEST(KneeboardApps, PlaceAppBeforeWhenSomethingIsGone) {
  const auto start =
    With({Kneeboard(K1), Kneeboard(K2)}, {{K1, false, {A}}, {K2, false, {B}}});
  auto k = start;
  EXPECT_FALSE(PlaceAppBefore(k, A, K1, K2, B, {B})) << "the app";
  EXPECT_FALSE(PlaceAppBefore(k, A, K1, X, B, {A, B})) << "the kneeboard";
  EXPECT_FALSE(PlaceAppBefore(k, A, X, K1, B, {A, B})) << "the source";
  EXPECT_FALSE(PlaceAppBefore(k, A, K2, K1, B, {A, B})) << "taken off K2";
  EXPECT_EQ(k, start);
}

TEST(KneeboardApps, StepApp) {
  const Guids available {A, B, C};
  auto k = With({Kneeboard(K1)}, {{K1, false, {A, X, B, C}}});
  EXPECT_FALSE(StepApp(k, K1, A, true, available));
  EXPECT_FALSE(StepApp(k, K1, C, false, available));
  EXPECT_FALSE(StepApp(k, K1, X, true, available));
  EXPECT_FALSE(StepApp(k, K2, A, false, available));
  EXPECT_EQ(List(k, K1), (Guids {A, X, B, C}));
  EXPECT_TRUE(StepApp(k, K1, A, false, available));
  EXPECT_EQ(Shown(k, K1, available), (Guids {B, A, C}));
  EXPECT_TRUE(StepApp(k, K1, A, false, available));
  EXPECT_EQ(Shown(k, K1, available), (Guids {B, C, A}));
  EXPECT_TRUE(StepApp(k, K1, A, true, available));
  EXPECT_EQ(Shown(k, K1, available), (Guids {B, A, C}));
  EXPECT_TRUE(std::ranges::contains(List(k, K1), X));
}

TEST(KneeboardApps, AssignAppsTarget) {
  using Target = AssignAppsTarget;
  EXPECT_EQ(Target {}.ToString(), "");
  EXPECT_EQ(Target::Parse(""), Target {});
  for (const auto& it: {Target {.mApp = A}, Target {.mKneeboard = K1}}) {
    EXPECT_NE(it.ToString(), "");
    EXPECT_EQ(Target::Parse(it.ToString()), it);
  }
  const winrt::guid id {"12345678-9abc-def0-1234-56789abcdef0"};
  for (const auto text: {
         "app:{12345678-9ABC-DEF0-1234-56789ABCDEF0}",
         "app:12345678-9abc-def0-1234-56789abcdef0",
       }) {
    EXPECT_EQ(Target::Parse(text), Target {.mApp = id}) << text;
  }
  for (const auto text: {
         "app:",
         "app:{}",
         "app:{12345678-9abc-def0-1234-56789abcdef0",
         "app:12345678-9abc-def0-1234-56789abcdefg",
         "tab:12345678-9abc-def0-1234-56789abcdef0",
         "12345678-9abc-def0-1234-56789abcdef0",
       }) {
    EXPECT_EQ(Target::Parse(text), Target {}) << text;
  }
}

TEST(KneeboardApps, FindAppOnNoKneeboard) {
  const Guids available {A, B, C};
  auto k = With({Kneeboard(K1)}, {{K1, false, {A}}});
  EXPECT_EQ(FindAppOnNoKneeboard(k, {A, C, B}, available), C);
  EXPECT_EQ(FindAppOnNoKneeboard(k, {A}, available), std::nullopt);
  // C isn't on one either, but it's not one of those asked about
  EXPECT_EQ(FindAppOnNoKneeboard(k, {B}, available), B);
  EXPECT_EQ(FindAppOnNoKneeboard(k, {}, available), std::nullopt);
  // Not in this profile
  EXPECT_EQ(FindAppOnNoKneeboard(k, {X, B}, available), B);
  SetCycleAllApps(k, K1, true, available);
  EXPECT_EQ(FindAppOnNoKneeboard(k, {A, C, B}, available), std::nullopt);
}

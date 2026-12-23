// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/KneeboardsUndo.hpp>
#include <OpenKneeboard/SHM.hpp>

#include <gtest/gtest.h>

#include <functional>

using namespace OpenKneeboard;

namespace {
const winrt::guid A {"11111111-1111-1111-1111-111111111111"};
const winrt::guid B {"22222222-2222-2222-2222-222222222222"};
const winrt::guid K1 {"aaaaaaaa-1111-1111-1111-111111111111"};
const winrt::guid K2 {"aaaaaaaa-2222-2222-2222-222222222222"};
const winrt::guid K3 {"aaaaaaaa-3333-3333-3333-333333333333"};

/// K1 with app A, K2 with app B, and K3 mirroring K1
Kneeboards Start() {
  Kneeboards ret;
  ret.mViews.mViews = {
    {.mGuid = K1, .mName = "1", .mVR = ViewVRSettings::Independent({})},
    {.mGuid = K2, .mName = "2", .mVR = ViewVRSettings::Independent({})},
    {.mGuid = K3, .mName = "3", .mVR = ViewVRSettings::HorizontalMirrorOf(K1)},
  };
  ret.mApps.mKneeboards = {{K1, false, {A}}, {K2, false, {B}}};
  return ret;
}

ViewSettings& Find(Kneeboards& k, const winrt::guid& id) {
  return *std::ranges::find(k.mViews.mViews, id, &ViewSettings::mGuid);
}
bool Has(const Kneeboards& k, const winrt::guid& id) {
  return std::ranges::contains(k.mViews.mViews, id, &ViewSettings::mGuid);
}

void Move(Kneeboards& k, const winrt::guid& id, float x) {
  auto vr = Find(k, id).mVR.GetIndependentSettings();
  vr.mPose.mX = x;
  Find(k, id).mVR.SetIndependentSettings(vr);
}
float GetX(Kneeboards& k, const winrt::guid& id) {
  return Find(k, id).mVR.GetIndependentSettings().mPose.mX;
}

/// Changes by the page
struct Page {
  Kneeboards mK {Start()};
  KneeboardsUndo mUndo {mK};

  void Move(const winrt::guid& id, float x) {
    const auto before = mK;
    ::Move(mK, id, x);
    mUndo.Add(before, mK, id);
  }
  void Delete(const winrt::guid& id) {
    const auto before = mK;
    DeleteKneeboard(mK, id);
    mUndo.Add(before, mK, id);
  }
  void Apps(const winrt::guid& id, std::function<void(Kneeboards&)> change) {
    const auto before = mK;
    change(mK);
    mUndo.Add(before, mK, id);
  }
  winrt::guid Add() {
    const auto before = mK;
    const auto id = AddKneeboard(mK).value();
    mUndo.Add(before, mK, id);
    return id;
  }
  bool Undo(const Guids& available = {A, B}) {
    return mUndo.Undo(mK, available).has_value();
  }
};
}// namespace

TEST(KneeboardsUndo, NothingToUndo) {
  Page p;
  EXPECT_FALSE(p.mUndo.CanUndo());
  EXPECT_FALSE(p.Undo());
  p.Move(K1, GetX(p.mK, K1));
  EXPECT_FALSE(p.mUndo.CanUndo()) << "it was there already";
  EXPECT_EQ(p.mK, Start());
}

TEST(KneeboardsUndo, StepsBackThroughEveryKindOfChange) {
  Page p;
  std::vector<Kneeboards> states {p.mK};
  p.Move(K1, 0.5f);
  states.push_back(p.mK);
  p.Delete(K2);
  states.push_back(p.mK);
  p.Add();
  states.push_back(p.mK);
  p.Move(K1, 0.6f);
  while (!states.empty()) {
    EXPECT_TRUE(p.mUndo.CanUndo());
    EXPECT_TRUE(p.Undo());
    EXPECT_EQ(p.mK.mViews, states.back().mViews);
    EXPECT_TRUE(
      std::ranges::is_permutation(
        p.mK.mApps.mKneeboards, states.back().mApps.mKneeboards));
    states.pop_back();
  }
  EXPECT_FALSE(p.mUndo.CanUndo());
}

TEST(KneeboardsUndo, NameGoesBack) {
  Page p;
  p.Apps(K1, [](Kneeboards& k) { Find(k, K1).mName = "Left knee"; });
  EXPECT_TRUE(p.Undo());
  EXPECT_EQ(p.mK, Start());
}

TEST(KneeboardsUndo, DeletedSourceGetsItsMirrorBack) {
  Page p;
  p.Delete(K1);
  EXPECT_EQ(Find(p.mK, K3).mVR.GetType(), ViewVRSettings::Type::Independent);
  p.Move(K3, 0.7f);
  EXPECT_TRUE(p.Undo());
  EXPECT_TRUE(p.Undo());
  EXPECT_EQ(p.mK.mViews, Start().mViews);
}

TEST(KneeboardsUndo, OtherChangesDropAllButDeletions) {
  Page p;
  p.Move(K1, 0.5f);
  p.Delete(K2);
  p.Move(K1, 0.6f);
  Move(p.mK, K1, 0.7f);// not by the page
  p.mUndo.Update(p.mK);

  EXPECT_TRUE(p.Undo());
  EXPECT_TRUE(Has(p.mK, K2));
  EXPECT_FLOAT_EQ(GetX(p.mK, K1), 0.7f) << "the other change stays";
  EXPECT_EQ(GetAppList(p.mK.mApps, K2).mApps, Guids {B});
  EXPECT_FALSE(p.mUndo.CanUndo());
  EXPECT_FALSE(p.Undo());
}

TEST(KneeboardsUndo, OtherChangesDropWhatCameBeforeTheDeletion) {
  Page p;
  p.Move(K2, 0.5f);
  p.Delete(K2);
  Move(p.mK, K1, 0.7f);
  p.mUndo.Update(p.mK);
  EXPECT_TRUE(p.Undo());
  EXPECT_FLOAT_EQ(GetX(p.mK, K2), 0.5f);
  EXPECT_FALSE(p.mUndo.CanUndo());
}

TEST(KneeboardsUndo, OtherChangesAreNoticedWithoutUpdate) {
  Page p;
  p.Move(K1, 0.5f);
  Move(p.mK, K1, 0.6f);
  p.Move(K2, 0.7f);
  EXPECT_TRUE(p.Undo());
  EXPECT_FALSE(p.Undo());
  EXPECT_FLOAT_EQ(GetX(p.mK, K1), 0.6f);

  p.Move(K1, 0.8f);
  Move(p.mK, K2, 0.9f);
  EXPECT_FALSE(p.Undo());
  EXPECT_FLOAT_EQ(GetX(p.mK, K1), 0.8f);
}

TEST(KneeboardsUndo, UpdateWithTheSameKeepsEverything) {
  Page p;
  p.Move(K1, 0.5f);
  p.mUndo.Update(p.mK);
  EXPECT_TRUE(p.mUndo.CanUndo());
}

TEST(KneeboardsUndo, DeletionUndoneElsewhereIsDropped) {
  Page p;
  const auto before = p.mK;
  p.Delete(K2);
  RestoreKneeboard(p.mK, before, K2, {A, B});
  p.mUndo.Update(p.mK);
  EXPECT_FALSE(p.mUndo.CanUndo());
}

TEST(KneeboardsUndo, NeverBringsBackDeletedApps) {
  Page p;
  p.Move(K2, 0.5f);
  p.Delete(K2);
  // On no other kneeboard, so deleting it changes nothing here
  RemoveAppFromKneeboards(p.mK, B);
  EXPECT_TRUE(p.Undo({A}));
  EXPECT_TRUE(p.Undo({A}));
  EXPECT_EQ(p.mK.mViews, Start().mViews);
  EXPECT_TRUE(GetAppList(p.mK.mApps, K2).mApps.empty());
}

TEST(KneeboardsUndo, NoRoomToBringItBack) {
  Page p;
  while (p.mK.mViews.mViews.size() < MaxViewCount) {
    AddKneeboard(p.mK);
  }
  p.Delete(K2);
  AddKneeboard(p.mK);
  p.mUndo.Update(p.mK);
  EXPECT_FALSE(p.mUndo.CanUndo());
  EXPECT_FALSE(p.Undo());
  DeleteKneeboard(p.mK, K1);
  p.mUndo.Update(p.mK);
  EXPECT_TRUE(p.Undo()) << "there is room again";
}

TEST(KneeboardsUndo, LastDeletion) {
  Page p;
  EXPECT_FALSE(p.mUndo.GetLastDeletion());
  p.Delete(K1);
  p.Delete(K2);
  p.Move(K3, 0.5f);
  EXPECT_EQ(p.mUndo.GetLastDeletion()->mID, K2);
  p.Undo();
  p.Undo();
  EXPECT_EQ(p.mUndo.GetLastDeletion()->mID, K1);
  p.Undo();
  EXPECT_FALSE(p.mUndo.GetLastDeletion());
}

TEST(KneeboardsUndo, StepsBackThroughAppChanges) {
  Page p;
  std::vector<Kneeboards> states {p.mK};
  const auto change = [&](const winrt::guid& id, auto f) {
    p.Apps(id, f);
    states.push_back(p.mK);
  };
  change(K2, [](auto& k) { PlaceApp(k, A, K1, K2, 0); });
  // K3 has no list yet
  change(K3, [](auto& k) { PlaceApp(k, B, std::nullopt, K3, 0); });
  change(K3, [](auto& k) { SetCycleAllApps(k, K3, false, {A, B}); });
  change(K2, [](auto& k) { TakeAppOff(k, K2, A); });
  p.Move(K1, 0.5f);
  while (!states.empty()) {
    EXPECT_TRUE(p.Undo());
    EXPECT_EQ(p.mK, states.back());
    states.pop_back();
  }
  EXPECT_FALSE(p.mUndo.CanUndo());
}

TEST(KneeboardsUndo, UndoingAppChangesNeverBringsBackDeletedApps) {
  Page p;
  // Not in the profile, and not kept: a place in the list all the same
  const winrt::guid unknown {"99999999-9999-9999-9999-999999999999"};
  p.mK.mApps.mKneeboards = {{K1, false, {A, B, unknown}}};
  p.Apps(K1, [](auto& k) { TakeAppOff(k, K1, A); });
  p.Apps(K1, [](auto& k) { TakeAppOff(k, K1, B); });
  // On no kneeboard anymore, so deleting B changes nothing here
  EXPECT_TRUE(p.Undo({A}));
  EXPECT_EQ(GetAppList(p.mK.mApps, K1).mApps, Guids {unknown});
  EXPECT_TRUE(p.Undo({A}));
  EXPECT_EQ(GetAppList(p.mK.mApps, K1).mApps, (Guids {A, unknown}));
}

TEST(KneeboardsUndo, UndoingAMoveKeepsWhatARestoredKneeboardShows) {
  Page p;
  p.Move(K2, 0.5f);
  p.Delete(K2);
  EXPECT_TRUE(p.Undo({A}));
  // Its only app is gone, so it cycles instead of being blank
  EXPECT_TRUE(GetAppList(p.mK.mApps, K2).mCycleAllApps);
  EXPECT_TRUE(p.Undo({A}));
  EXPECT_TRUE(GetAppList(p.mK.mApps, K2).mCycleAllApps);
}

TEST(KneeboardsUndo, RestoresTheAppItStartsWith) {
  Page p;
  const auto startWith = [&](const winrt::guid& app) {
    p.Apps(K1, [&](Kneeboards& k) { k.mViews.mViews.at(0).mDefaultTabID = app; });
  };
  startWith(A);
  startWith(B);
  EXPECT_TRUE(p.Undo());
  EXPECT_EQ(p.mK.mViews.mViews.at(0).mDefaultTabID, A);
  startWith(B);
  // A was deleted since
  EXPECT_TRUE(p.Undo({B}));
  EXPECT_EQ(p.mK.mViews.mViews.at(0).mDefaultTabID, B);
}

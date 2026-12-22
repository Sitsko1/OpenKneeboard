// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/KneeboardText.hpp>

#include <gtest/gtest.h>

using namespace OpenKneeboard;

namespace {
const winrt::guid A {"11111111-1111-1111-1111-111111111111"};
const winrt::guid B {"22222222-2222-2222-2222-222222222222"};
const winrt::guid Main {"aaaaaaaa-1111-1111-1111-111111111111"};
const winrt::guid Notes {"aaaaaaaa-2222-2222-2222-222222222222"};
const winrt::guid Map {"aaaaaaaa-3333-3333-3333-333333333333"};

/// Each kneeboard cycles through all apps, or shows only the ones in its list
Kneeboards With(const KneeboardAppList& main, Guids notes, Guids map) {
  Kneeboards ret;
  ret.mViews.mViews = {
    {.mGuid = Main, .mName = "Main"},
    {.mGuid = Notes, .mName = "Notes"},
    {.mGuid = Map, .mName = "Map"},
  };
  ret.mApps.mKneeboards = {
    main, {Notes, false, std::move(notes)}, {Map, false, std::move(map)}};
  return ret;
}
}// namespace

TEST(KneeboardText, DescribeKneeboards) {
  const KneeboardAppList onlyA {Main, false, {A}};
  EXPECT_EQ(DescribeKneeboards(With(onlyA, {}, {}), A, {A, B}), "On Main");
  EXPECT_EQ(
    DescribeKneeboards(With(onlyA, {A}, {}), A, {A, B}), "On Main and Notes");
  EXPECT_EQ(
    DescribeKneeboards(With(onlyA, {A}, {B, A}), A, {A, B}),
    "On Main, Notes and Map");
  EXPECT_EQ(
    DescribeKneeboards(With(onlyA, {A}, {}), B, {A, B}),
    "Not on any kneeboard");
  Kneeboards none;
  none.mViews.mViews.clear();
  EXPECT_EQ(DescribeKneeboards(none, A, {A}), "Not on any kneeboard");
}

TEST(KneeboardText, KneeboardThatCyclesThroughAllAppsCounts) {
  const KneeboardAppList all {Main, true, {A}};
  EXPECT_EQ(
    DescribeKneeboards(With(all, {}, {B}), B, {A, B}), "On Main and Map");
}

TEST(KneeboardText, KneeboardNamesOfSeveralApps) {
  const auto k = With({Main, false, {A}}, {B}, {A, B});
  EXPECT_EQ(
    GetKneeboardNames(k, {B, A}, {A, B}),
    (std::vector<std::string> {"Main", "Notes", "Map"}));
}

TEST(KneeboardText, RemoveApp) {
  EXPECT_EQ(
    RemoveAppText({"Main", "Notes"}, false),
    "It's on Main and Notes. If you keep its settings, you can restore it "
    "later with its bookmarks and places on kneeboards.");
  EXPECT_EQ(
    RemoveAppText({}, true),
    "It isn't on any kneeboard. If you keep its settings, you can restore it "
    "later with its bookmarks and places on kneeboards. The original file "
    "isn't deleted.");
}

TEST(KneeboardText, UninstallPlugin) {
  EXPECT_TRUE(
    UninstallPluginText({"Map", "Log"}, {"Main"})
      .starts_with("This removes Map and Log from this profile (on Main). "));
  EXPECT_TRUE(
    UninstallPluginText({"Map"}, {})
      .starts_with(
        "This removes Map from this profile (not on any kneeboard). "));
}

TEST(KneeboardText, RestorePluginApps) {
  EXPECT_EQ(
    RestorePluginAppsText("Tools", {"Map"}),
    "The plugin 'Tools' is now installed. You kept the settings of its app "
    "Map. Do you want to restore the app, with its bookmarks and places on "
    "kneeboards?");
  EXPECT_EQ(
    RestorePluginAppsText("Tools", {"Map", "Log"}),
    "The plugin 'Tools' is now installed. You kept the settings of its apps "
    "Map and Log. Do you want to restore the apps, with their bookmarks and "
    "places on kneeboards?");
}

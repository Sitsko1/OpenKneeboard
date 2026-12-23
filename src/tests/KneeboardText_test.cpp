// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/KneeboardText.hpp>

#include <gtest/gtest.h>

#include <numbers>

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

TEST(KneeboardText, CountApps) {
  EXPECT_EQ(CountApps(0), "No apps");
  EXPECT_EQ(CountApps(1), "1 app");
  EXPECT_EQ(CountApps(2), "2 apps");
}

TEST(KneeboardText, DescribeApps) {
  EXPECT_EQ(DescribeApps(0, {}, true), "No apps yet.");
  EXPECT_EQ(DescribeApps(0, {}, false), "No apps yet.");
  EXPECT_EQ(DescribeApps(1, {}, true), "1 app.");
  EXPECT_EQ(DescribeApps(9, {}, true), "9 apps.");
  EXPECT_EQ(
    DescribeApps(9, {"Radio log"}, true),
    "9 apps. Radio log isn't on any kneeboard.");
  EXPECT_EQ(
    DescribeApps(9, {"Radio log", "Notes"}, true),
    "9 apps. Radio log and Notes aren't on any kneeboard.");
  // Names would get too long
  EXPECT_EQ(
    DescribeApps(9, {"A", "B", "C"}, true),
    "9 apps. 3 of them aren't on any kneeboard.");
  EXPECT_EQ(
    DescribeApps(3, {"A", "B", "C"}, true),
    "3 apps. None of them is on a kneeboard.");
  // Without kneeboards, that's true for each of them
  EXPECT_EQ(DescribeApps(1, {"A"}, false), "1 app ready to use.");
  EXPECT_EQ(DescribeApps(2, {"A", "B"}, false), "2 apps ready to use.");
}

TEST(KneeboardText, DescribeAppsKeepsBraces) {
  EXPECT_EQ(
    DescribeApps(2, {"{0} {}"}, true),
    "2 apps. {0} {} isn't on any kneeboard.");
}

TEST(KneeboardText, CountMore) {
  EXPECT_EQ(CountMore(0, 4), "");
  EXPECT_EQ(CountMore(4, 4), "");
  EXPECT_EQ(CountMore(5, 4), "and 1 more");
  EXPECT_EQ(CountMore(16, 4), "and 12 more");
}

TEST(KneeboardText, FormatOffset) {
  EXPECT_EQ(FormatOffset(-0.17f, "left", "right"), "17 cm left");
  EXPECT_EQ(FormatOffset(0, "left", "right"), "0 cm");
  EXPECT_EQ(FormatOffset(0.055f, "left", "right"), "5.5 cm right");
  // Rounded
  EXPECT_EQ(FormatOffset(-0.0001f, "left", "right"), "0 cm");
  EXPECT_EQ(FormatOffset(0.12345f, "left", "right"), "12.3 cm right");
  EXPECT_EQ(FormatOffset(-1.5f, "below", "above"), "150 cm below");
  // Sizes
  EXPECT_EQ(FormatOffset(0.15f), "15 cm");
  EXPECT_EQ(FormatOffset(-0.15f), "-15 cm");
}

TEST(KneeboardText, ParseOffset) {
  const auto parse = [](std::string_view text) {
    return ParseOffset(text, "left", "right");
  };
  for (const auto text:
       {"17 cm left",
        "17 left",
        "-17",
        "\u221217 cm",
        " 17cm  Left ",
        "17 CM LEFT"}) {
    const auto value = parse(text);
    ASSERT_TRUE(value.has_value()) << text;
    EXPECT_FLOAT_EQ(*value, -0.17f) << text;
  }
  for (const auto text: {"17", "17 cm right", "17 right", "17.0 cm"}) {
    const auto value = parse(text);
    ASSERT_TRUE(value.has_value()) << text;
    EXPECT_FLOAT_EQ(*value, 0.17f) << text;
  }
  for (const auto text: {
         "abc",
         "",
         " ",
         "17 cm up",
         "cm",
         "left",
         "17 cm left left",
         "17 mm",
         "nan",
         "inf",
         "1e99",
         // Left or right?
         "-17 cm right",
         "-17 cm left",
       }) {
    EXPECT_FALSE(parse(text).has_value()) << text;
  }
  EXPECT_FLOAT_EQ(ParseOffset("15 cm").value_or(0), 0.15f);
  EXPECT_FALSE(ParseOffset("15 cm left").has_value());
}

// Otherwise, only moving the focus through a field would change its value
TEST(KneeboardText, OffsetsReadBackAsShown) {
  for (const auto value: {-0.1734f, 0.055f, 0.0f, -1.23456f, 0.62f}) {
    const auto text = FormatOffset(value, "below", "above");
    const auto parsed = ParseOffset(text, "below", "above");
    ASSERT_TRUE(parsed.has_value()) << text;
    EXPECT_NEAR(*parsed, value, 0.0006f) << text;
    EXPECT_EQ(FormatOffset(*parsed, "below", "above"), text);
  }
}

TEST(KneeboardText, Numbers) {
  EXPECT_EQ(FormatNumber(72, "\u00b0", 1), "72\u00b0");
  EXPECT_EQ(FormatNumber(5.625f, "\u00b0", 1), "5.6\u00b0");
  EXPECT_EQ(FormatNumber(-0.01f, "\u00b0", 1), "0\u00b0");
  EXPECT_EQ(FormatNumber(1.25f, "\u00d7", 2), "1.25\u00d7");
  EXPECT_EQ(FormatNumber(100, "%", 0), "100%");

  EXPECT_FLOAT_EQ(ParseNumber("72\u00b0", "\u00b0").value_or(0), 72);
  EXPECT_FLOAT_EQ(ParseNumber("\u22125.5", "\u00b0").value_or(0), -5.5f);
  EXPECT_FLOAT_EQ(ParseNumber("50 %", "%").value_or(0), 50);
  EXPECT_FALSE(ParseNumber("50 cm", "%").has_value());
  EXPECT_FALSE(ParseNumber("", "%").has_value());
}

TEST(KneeboardText, DescribePosition) {
  EXPECT_EQ(
    DescribePosition({.mX = -0.17f, .mEyeY = -0.62f}),
    "17 cm left, 62 cm below eye level");
  EXPECT_EQ(
    DescribePosition({.mX = 0.5f, .mEyeY = 0.055f}),
    "50 cm right, 5.5 cm above eye level");
  EXPECT_EQ(
    DescribePosition({.mX = 0, .mEyeY = -0.62f}),
    "Centered, 62 cm below eye level");
  EXPECT_EQ(
    DescribePosition({.mX = -0.17f, .mEyeY = 0}), "17 cm left, at eye level");
}

TEST(KneeboardText, Rotations) {
  constexpr auto pi = std::numbers::pi_v<float>;
  EXPECT_NEAR(RotationToDegrees(-pi / 3), 60, 1e-4f);
  EXPECT_NEAR(DegreesToRotation(60), -pi / 3, 1e-6f);
  // Hand-edited, or from an old version
  EXPECT_NEAR(RotationToDegrees(1.5f * pi), 90, 1e-3f);
  EXPECT_NEAR(DegreesToRotation(270), pi / 2, 1e-5f);
}

TEST(KneeboardText, DescribeFullPosition) {
  EXPECT_EQ(
    DescribeFullPosition({.mX = 0.17f, .mEyeY = -0.62f, .mZ = -0.42f}),
    "17 cm right, 62 cm below eye level, 42 cm forward");
  EXPECT_EQ(
    DescribeFullPosition({.mX = 0, .mEyeY = -0.62f, .mZ = 0.5f}),
    "Centered, 62 cm below eye level, 50 cm behind you");
  EXPECT_EQ(
    DescribeFullPosition({.mX = 0.17f, .mEyeY = 0, .mZ = 0}),
    "17 cm right, at eye level, 0 cm forward");
}

TEST(KneeboardText, PartlyRestored) {
  EXPECT_EQ(
    PartlyRestoredText({"Map"}, {"Log", "Notes"}),
    "Restored: Map. Not restored: Log and Notes, because the profile changed. "
    "What wasn't restored is still in Removed apps, in the profile you started "
    "from.");
}

// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/IHasTextSize.hpp>

#include <gtest/gtest.h>

using namespace OpenKneeboard;

TEST(TextSize, IsNotSetWithoutAValue) {
  EXPECT_EQ(LoadTextSize({}), std::nullopt);
  EXPECT_EQ(LoadTextSize({{"Path", "a.txt"}}), std::nullopt);
  EXPECT_EQ(LoadTextSize({{"FontSize", "12"}}), std::nullopt);
  EXPECT_EQ(LoadTextSize({{"FontSize", nullptr}}), std::nullopt);
  EXPECT_EQ(LoadTextSize({{"FontSize", true}}), std::nullopt);
}

TEST(TextSize, IsLoadedWithinTheRange) {
  EXPECT_EQ(LoadTextSize({{"FontSize", 12}}), 12.0f);
  EXPECT_EQ(LoadTextSize({{"FontSize", 12.5}}), 12.5f);
  EXPECT_EQ(LoadTextSize({{"FontSize", 0}}), IHasTextSize::MinTextSize);
  EXPECT_EQ(LoadTextSize({{"FontSize", 1e9}}), IHasTextSize::MaxTextSize);
}

TEST(TextSize, IsOnlySavedWhenSet) {
  nlohmann::json settings {{"Path", "a.txt"}};
  SaveTextSize(settings, std::nullopt);
  EXPECT_EQ(settings, (nlohmann::json {{"Path", "a.txt"}}));
  SaveTextSize(settings, 12.0f);
  EXPECT_EQ(LoadTextSize(settings), 12.0f);

  // An app that has no other settings
  nlohmann::json empty;
  SaveTextSize(empty, std::nullopt);
  EXPECT_TRUE(empty.is_null());
  SaveTextSize(empty, 12.0f);
  EXPECT_EQ(LoadTextSize(empty), 12.0f);
}

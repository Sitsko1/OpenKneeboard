// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/VRSettings.hpp>
#include <OpenKneeboard/json/VRSettings.hpp>
#include <OpenKneeboard/json.hpp>

#include <gtest/gtest.h>

using namespace OpenKneeboard;

TEST(VRSettings, DefaultRoundTrip) {
  // VRSettings{} -> json -> VRSettings == default.
  const VRSettings original {};
  const nlohmann::json j = original;
  EXPECT_EQ(j.get<VRSettings>(), original) << j.dump(2);
}

TEST(VRSettings, SparseJsonKeepsDefaults) {
  // json with one changed field -> that field set, all others == default.
  const auto j = nlohmann::json::parse(R"({"EnableSteamVR": false})");
  const auto parsed = j.get<VRSettings>();

  VRSettings expected {};
  expected.mEnableSteamVR = false;
  EXPECT_EQ(parsed, expected);
}

TEST(VRSettings, WithVRPageDefaults) {
  VRSettings current {};
  current.mEnableSteamVR = false;
  current.mEnableGazeInputFocus = false;
  current.mQuirks.mOpenXR_Upscaling = VRSettings::Quirks::Upscaling::AlwaysOn;
  current.mForceZoom = true;
  current.mRecenterCount = 3;

  auto expected = current;
  expected.mEnableSteamVR = true;
  expected.mEnableGazeInputFocus = true;
  EXPECT_EQ(WithVRPageDefaults(current, VRSettings {}), expected);

  // Another profile's defaults are the default profile's settings
  VRSettings parent {};
  parent.mEnableGazeInputFocus = false;
  parent.mQuirks.mOpenXR_Upscaling = VRSettings::Quirks::Upscaling::AlwaysOff;
  expected.mEnableGazeInputFocus = false;
  EXPECT_EQ(WithVRPageDefaults(current, parent), expected);
}

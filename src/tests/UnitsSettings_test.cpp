// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/AppSettings.hpp>
#include <OpenKneeboard/UnitsSettings.hpp>
#include <OpenKneeboard/json.hpp>

#include <gtest/gtest.h>

using namespace OpenKneeboard;

TEST(UnitsSettings, DefaultsToJSAPI) {
  EXPECT_EQ(
    ToJSAPI(UnitsSettings {}),
    (nlohmann::json {
      {"distance", "nm"},
      {"altitude", "ft"},
      {"speed", "kt"},
      {"fuel", "lb"}}));
}

TEST(UnitsSettings, NonDefaultRoundTrip) {
  const UnitsSettings v {
    DistanceUnit::Kilometers,
    AltitudeUnit::Meters,
    SpeedUnit::KilometersPerHour,
    FuelUnit::Kilograms};
  EXPECT_EQ(nlohmann::json(v).get<UnitsSettings>(), v);
  EXPECT_EQ(
    ToJSAPI(v),
    (nlohmann::json {
      {"distance", "km"},
      {"altitude", "m"},
      {"speed", "kmh"},
      {"fuel", "kg"}}));
}

TEST(UnitsSettings, OldAppSettingsLoadDefaults) {
  // An AppSettings JSON from before this phase: no "Units" key.
  const auto app
    = nlohmann::json {{"LastRunVersion", "1.12.0"}}.get<AppSettings>();
  EXPECT_EQ(app.mLastRunVersion, "1.12.0");
  EXPECT_EQ(app.mUnits, UnitsSettings {});
}

TEST(UnitsSettings, UnknownCodeFallsBackToDefault) {
  const auto v = nlohmann::json {{"Distance", "furlongs"}}.get<UnitsSettings>();
  EXPECT_EQ(v.mDistance, DistanceUnit::NauticalMiles);
}

TEST(UnitsSettings, AppSettingsRoundTrip) {
  AppSettings app;
  app.mUnits.mFuel = FuelUnit::Kilograms;
  EXPECT_EQ(
    nlohmann::json(app).get<AppSettings>().mUnits.mFuel, FuelUnit::Kilograms);
}

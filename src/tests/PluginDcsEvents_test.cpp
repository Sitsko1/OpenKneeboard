// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/DCSEvents.hpp>
#include <OpenKneeboard/PluginDcsEvents.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

using namespace OpenKneeboard;
using DCSEvents::EVT_SELF_DATA;

TEST(PluginDcsEvents, ForwardsAllowListedNamesWithoutPrefix) {
  for (const char* name:
       {"Aircraft",
        "Terrain",
        "SelfData",
        "Bullseye",
        "Origin",
        "Mission",
        "MissionTime",
        "SimulationStart",
        "Message",
        "FuelState",
        "Route"}) {
    const auto e = ToPluginDcsEvent(std::string("dcs/") + name, "1");
    ASSERT_TRUE(e.has_value()) << name;
    EXPECT_EQ(e->mName, name);
  }
}

TEST(PluginDcsEvents, DropsPathsAndUnknown) {
  for (const char* name:
       {"dcs/InstallPath",
        "dcs/SavedGamesPath",
        "dcs/SimulationStop",
        "dcs/SimulationPause",
        "dcs/Foo",
        "MultiEvent",
        "SelfData"}) {
    EXPECT_FALSE(ToPluginDcsEvent(name, "1").has_value()) << name;
  }
}

TEST(PluginDcsEvents, WrapsPlainStrings) {
  EXPECT_EQ(
    ToPluginDcsEvent("dcs/Aircraft", "F-16C_50")->mPayload, "\"F-16C_50\"");
  EXPECT_EQ(
    ToPluginDcsEvent("dcs/Terrain", "Caucasus")->mPayload, "\"Caucasus\"");
  const auto tricky = R"(a"b\c)";
  EXPECT_EQ(
    nlohmann::json::parse(ToPluginDcsEvent("dcs/Aircraft", tricky)->mPayload),
    tricky);
}

TEST(PluginDcsEvents, InvalidUtf8DoesNotThrow) {
  std::optional<PluginDcsEvent> e;
  ASSERT_NO_THROW(e = ToPluginDcsEvent("dcs/Aircraft", "Op\xE9ration"));
  ASSERT_TRUE(e.has_value());
  EXPECT_TRUE(nlohmann::json::parse(e->mPayload).is_string());
}

TEST(PluginDcsEvents, MissionIsFileNameOnly) {
  EXPECT_EQ(
    ToPluginDcsEvent(
      "dcs/Mission", R"(C:\Users\x\Saved Games\DCS\Missions\Op Red.miz)")
      ->mPayload,
    "\"Op Red.miz\"");
  EXPECT_EQ(
    ToPluginDcsEvent("dcs/Mission", "/a/b/c.miz")->mPayload, "\"c.miz\"");
}

TEST(PluginDcsEvents, JsonPayloadsPassThrough) {
  const auto json = R"({"LatLongAlt":{"Lat":1}})";
  EXPECT_EQ(ToPluginDcsEvent(EVT_SELF_DATA, json)->mPayload, json);
}

TEST(PluginDcsEventCache, KeepsLatestPerNameInFirstSeenOrder) {
  const PluginDcsEvent r1 {"Route", "1"};
  const PluginDcsEvent s1 {"SelfData", "s"};
  const PluginDcsEvent r2 {"Route", "2"};
  PluginDcsEventCache cache;
  cache.Remember(r1);
  cache.Remember(s1);
  cache.Remember(r2);
  EXPECT_EQ(cache.Snapshot(), (std::vector {r2, s1}));
}

TEST(PluginDcsEventCache, IgnoresMessages) {
  PluginDcsEventCache cache;
  cache.Remember({"Message", "\"m\""});
  EXPECT_TRUE(cache.Snapshot().empty());
}

TEST(PluginDcsEventCache, ClearEmpties) {
  PluginDcsEventCache cache;
  cache.Remember({"FuelState", "{}"});
  ASSERT_EQ(cache.Snapshot().size(), 1);
  cache.Clear();
  EXPECT_TRUE(cache.Snapshot().empty());
}

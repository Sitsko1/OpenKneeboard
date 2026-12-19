// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/PluginMission.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <string>
#include <vector>

using namespace OpenKneeboard;
using Change = PluginMission::Change;
using namespace std::chrono_literals;

namespace {
const PluginMission::Clock::time_point T0 {};

std::string Time(double secondsSinceStart) {
  return nlohmann::json {{"secondsSinceStart", secondsSinceStart}}.dump();
}
}// namespace

TEST(PluginMission, StartStop) {
  PluginMission m;
  EXPECT_EQ(m.OnAPIEvent("dcs/SimulationStart", "{}", T0), Change::Started);
  EXPECT_TRUE(m.IsRunning());
  EXPECT_EQ(m.OnAPIEvent("dcs/SimulationStop", "{}", T0 + 1s), Change::Ended);
  EXPECT_FALSE(m.IsRunning());
  EXPECT_EQ(m.OnAPIEvent("dcs/SimulationStop", "{}", T0 + 2s), Change::None);
}

TEST(PluginMission, StartWhileRunningRestarts) {
  PluginMission m;
  m.OnAPIEvent("dcs/SimulationStart", "{}", T0);
  EXPECT_EQ(
    m.OnAPIEvent("dcs/SimulationStart", "{}", T0 + 1s), Change::Restarted);
  EXPECT_TRUE(m.IsRunning());
}

TEST(PluginMission, MissionTimeStartsWhenNotRunning) {
  // OpenKneeboard started mid-mission.
  PluginMission m;
  EXPECT_EQ(m.OnAPIEvent("dcs/MissionTime", Time(120), T0), Change::Started);
  EXPECT_TRUE(m.IsRunning());
  EXPECT_EQ(m.OnAPIEvent("dcs/MissionTime", Time(121), T0 + 1s), Change::None);
}

TEST(PluginMission, MissionTimeZeroDoesNotStart) {
  PluginMission m;
  EXPECT_EQ(m.OnAPIEvent("dcs/MissionTime", Time(0), T0), Change::None);
  EXPECT_EQ(m.OnAPIEvent("dcs/MissionTime", "{}", T0), Change::None);
  EXPECT_EQ(m.OnAPIEvent("dcs/MissionTime", "not json", T0), Change::None);
  EXPECT_FALSE(m.IsRunning());
}

// The hook's real order: `sendState()` sends MissionTime whenever a mission
// is set, at load begin and before SimulationStart, with model time 0.
TEST(PluginMission, HookOrderStartsAndEndsOnce) {
  PluginMission m;
  std::vector<Change> changes;
  auto ev = [&](std::string_view name, std::string_view value, auto at) {
    if (const auto c = m.OnAPIEvent(name, value, at); c != Change::None) {
      changes.push_back(c);
    }
  };
  auto tick = [&](auto at) {
    if (const auto c = m.OnTick(at); c != Change::None) {
      changes.push_back(c);
    }
  };
  // Load-begin batch; a long load.
  ev("dcs/Mission", "\"a.miz\"", T0);
  ev("dcs/MissionTime", Time(0), T0);
  ev("dcs/Terrain", "\"Caucasus\"", T0);
  tick(T0 + 45s);
  // Sim-start batch, then SimulationStart.
  ev("dcs/Aircraft", "\"F-16C_50\"", T0 + 60s);
  ev("dcs/Mission", "\"a.miz\"", T0 + 60s);
  ev("dcs/MissionTime", Time(0), T0 + 60s);
  ev("dcs/SimulationStart", "{}", T0 + 60s);
  // Frames.
  ev("dcs/MissionTime", Time(0.5), T0 + 61s);
  ev("dcs/MissionTime", Time(1), T0 + 62s);
  tick(T0 + 63s);
  ev("dcs/SimulationStop", "{}", T0 + 64s);
  // A trailing MissionTime from the last frame batch.
  ev("dcs/MissionTime", Time(1.5), T0 + 64s);
  tick(T0 + 120s);

  EXPECT_EQ(changes, (std::vector {Change::Started, Change::Ended}));
  EXPECT_FALSE(m.IsRunning());
}

TEST(PluginMission, MissionTimeAfterStopWaitsForSilence) {
  PluginMission m;
  m.OnAPIEvent("dcs/SimulationStart", "{}", T0);
  m.OnAPIEvent("dcs/SimulationStop", "{}", T0 + 1s);
  EXPECT_EQ(m.OnAPIEvent("dcs/MissionTime", Time(5), T0 + 2s), Change::None);
  EXPECT_EQ(m.OnAPIEvent("dcs/MissionTime", Time(5), T0 + 31s), Change::None);
  // 30 s with no DCS events: OpenKneeboard may now be seeing another session.
  EXPECT_EQ(
    m.OnAPIEvent("dcs/MissionTime", Time(5), T0 + 61s), Change::Started);
}

TEST(PluginMission, SimulationStartAfterStopStarts) {
  PluginMission m;
  m.OnAPIEvent("dcs/SimulationStart", "{}", T0);
  m.OnAPIEvent("dcs/SimulationStop", "{}", T0 + 1s);
  EXPECT_EQ(
    m.OnAPIEvent("dcs/SimulationStart", "{}", T0 + 2s), Change::Started);
  m.OnAPIEvent("dcs/SimulationStop", "{}", T0 + 3s);
  EXPECT_EQ(
    m.OnAPIEvent("dcs/SimulationStart", "{}", T0 + 4s), Change::Started);
  // The latch is cleared: a later mid-mission MissionTime is a normal frame.
  EXPECT_EQ(m.OnAPIEvent("dcs/MissionTime", Time(1), T0 + 5s), Change::None);
  EXPECT_TRUE(m.IsRunning());
}

TEST(PluginMission, StopClearsPause) {
  PluginMission m;
  m.OnAPIEvent("dcs/SimulationStart", "{}", T0);
  m.OnAPIEvent("dcs/SimulationPause", "{}", T0 + 1s);
  m.OnAPIEvent("dcs/SimulationStop", "{}", T0 + 2s);
  m.OnAPIEvent("dcs/SimulationStart", "{}", T0 + 3s);
  EXPECT_EQ(m.OnTick(T0 + 33s), Change::Ended);
}

TEST(PluginMission, StartClearsPause) {
  PluginMission m;
  m.OnAPIEvent("dcs/SimulationStart", "{}", T0);
  m.OnAPIEvent("dcs/SimulationPause", "{}", T0 + 1s);
  EXPECT_EQ(
    m.OnAPIEvent("dcs/SimulationStart", "{}", T0 + 2s), Change::Restarted);
  EXPECT_EQ(m.OnTick(T0 + 32s), Change::Ended);
}

TEST(PluginMission, RestartedRefreshesSilence) {
  PluginMission m;
  m.OnAPIEvent("dcs/SimulationStart", "{}", T0);
  m.OnAPIEvent("dcs/SimulationStart", "{}", T0 + 20s);
  EXPECT_EQ(m.OnTick(T0 + 49s), Change::None);
  EXPECT_EQ(m.OnTick(T0 + 50s), Change::Ended);
}

TEST(PluginMission, PauseWhileIdle) {
  PluginMission m;
  EXPECT_EQ(m.OnAPIEvent("dcs/SimulationPause", "{}", T0), Change::None);
  EXPECT_FALSE(m.IsRunning());
  // A later start isn't paused.
  m.OnAPIEvent("dcs/SimulationStart", "{}", T0 + 1s);
  EXPECT_EQ(m.OnTick(T0 + 31s), Change::Ended);
}

TEST(PluginMission, OtherDcsEventsDoNotStart) {
  PluginMission m;
  EXPECT_EQ(m.OnAPIEvent("dcs/SelfData", "{}", T0), Change::None);
  EXPECT_EQ(m.OnAPIEvent("dcs/Aircraft", "{}", T0), Change::None);
  EXPECT_FALSE(m.IsRunning());
}

TEST(PluginMission, SilenceEndsAfter30s) {
  PluginMission m;
  m.OnAPIEvent("dcs/SimulationStart", "{}", T0);
  EXPECT_EQ(m.OnTick(T0 + 29s), Change::None);
  EXPECT_EQ(m.OnTick(T0 + 30s), Change::Ended);
  EXPECT_FALSE(m.IsRunning());
}

TEST(PluginMission, EventsRefreshSilence) {
  PluginMission m;
  m.OnAPIEvent("dcs/SimulationStart", "{}", T0);
  m.OnAPIEvent("dcs/SelfData", "{}", T0 + 20s);
  EXPECT_EQ(m.OnTick(T0 + 45s), Change::None);
  EXPECT_EQ(m.OnTick(T0 + 50s), Change::Ended);
}

TEST(PluginMission, PauseSuspendsSilence) {
  PluginMission m;
  m.OnAPIEvent("dcs/SimulationStart", "{}", T0);
  m.OnAPIEvent("dcs/SimulationPause", "{}", T0 + 1s);
  EXPECT_EQ(m.OnTick(T0 + 10min), Change::None);
  m.OnAPIEvent("dcs/SimulationResume", "{}", T0 + 10min);
  EXPECT_EQ(m.OnTick(T0 + 10min + 29s), Change::None);
  EXPECT_EQ(m.OnTick(T0 + 10min + 30s), Change::Ended);
}

TEST(PluginMission, NonDcsEventsIgnored) {
  PluginMission m;
  EXPECT_EQ(m.OnAPIEvent("RemoteUserAction", "{}", T0), Change::None);
  EXPECT_FALSE(m.IsRunning());
  m.OnAPIEvent("dcs/SimulationStart", "{}", T0);
  EXPECT_EQ(m.OnAPIEvent("RemoteUserAction", "{}", T0 + 25s), Change::None);
  EXPECT_EQ(m.OnTick(T0 + 30s), Change::Ended);
}

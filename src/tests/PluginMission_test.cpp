// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/PluginMission.hpp>

#include <gtest/gtest.h>

using namespace OpenKneeboard;
using Change = PluginMission::Change;
using namespace std::chrono_literals;

namespace {
const PluginMission::Clock::time_point T0 {};
}

TEST(PluginMission, StartStop) {
  PluginMission m;
  EXPECT_EQ(m.OnAPIEvent("dcs/SimulationStart", T0), Change::Started);
  EXPECT_TRUE(m.IsRunning());
  EXPECT_EQ(m.OnAPIEvent("dcs/SimulationStop", T0 + 1s), Change::Ended);
  EXPECT_FALSE(m.IsRunning());
  EXPECT_EQ(m.OnAPIEvent("dcs/SimulationStop", T0 + 2s), Change::None);
}

TEST(PluginMission, StartWhileRunningRestarts) {
  PluginMission m;
  m.OnAPIEvent("dcs/SimulationStart", T0);
  EXPECT_EQ(m.OnAPIEvent("dcs/SimulationStart", T0 + 1s), Change::Restarted);
  EXPECT_TRUE(m.IsRunning());
}

TEST(PluginMission, MissionTimeStartsWhenNotRunning) {
  PluginMission m;
  EXPECT_EQ(m.OnAPIEvent("dcs/MissionTime", T0), Change::Started);
  EXPECT_TRUE(m.IsRunning());
  EXPECT_EQ(m.OnAPIEvent("dcs/MissionTime", T0 + 1s), Change::None);
}

TEST(PluginMission, OtherDcsEventsDoNotStart) {
  PluginMission m;
  EXPECT_EQ(m.OnAPIEvent("dcs/SelfData", T0), Change::None);
  EXPECT_EQ(m.OnAPIEvent("dcs/Aircraft", T0), Change::None);
  EXPECT_FALSE(m.IsRunning());
}

TEST(PluginMission, SilenceEndsAfter30s) {
  PluginMission m;
  m.OnAPIEvent("dcs/SimulationStart", T0);
  EXPECT_EQ(m.OnTick(T0 + 29s), Change::None);
  EXPECT_EQ(m.OnTick(T0 + 30s), Change::Ended);
  EXPECT_FALSE(m.IsRunning());
}

TEST(PluginMission, EventsRefreshSilence) {
  PluginMission m;
  m.OnAPIEvent("dcs/SimulationStart", T0);
  m.OnAPIEvent("dcs/SelfData", T0 + 20s);
  EXPECT_EQ(m.OnTick(T0 + 45s), Change::None);
  EXPECT_EQ(m.OnTick(T0 + 50s), Change::Ended);
}

TEST(PluginMission, PauseSuspendsSilence) {
  PluginMission m;
  m.OnAPIEvent("dcs/SimulationStart", T0);
  m.OnAPIEvent("dcs/SimulationPause", T0 + 1s);
  EXPECT_EQ(m.OnTick(T0 + 10min), Change::None);
  m.OnAPIEvent("dcs/SimulationResume", T0 + 10min);
  EXPECT_EQ(m.OnTick(T0 + 10min + 29s), Change::None);
  EXPECT_EQ(m.OnTick(T0 + 10min + 30s), Change::Ended);
}

TEST(PluginMission, NonDcsEventsIgnored) {
  PluginMission m;
  EXPECT_EQ(m.OnAPIEvent("RemoteUserAction", T0), Change::None);
  EXPECT_FALSE(m.IsRunning());
  m.OnAPIEvent("dcs/SimulationStart", T0);
  EXPECT_EQ(m.OnAPIEvent("RemoteUserAction", T0 + 25s), Change::None);
  EXPECT_EQ(m.OnTick(T0 + 30s), Change::Ended);
}

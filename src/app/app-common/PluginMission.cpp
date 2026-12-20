// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/DCSEvents.hpp>
#include <OpenKneeboard/PluginMission.hpp>

namespace OpenKneeboard {

using namespace DCSEvents;

PluginMission::Change PluginMission::Begin() {
  const auto ret = mRunning ? Change::Restarted : Change::Started;
  mRunning = true;
  mPaused = false;
  return ret;
}

PluginMission::Change PluginMission::OnAPIEvent(
  std::string_view apiName,
  std::string_view value,
  Clock::time_point now) {
  if (!apiName.starts_with("dcs/")) {
    return Change::None;
  }
  if (mStopped && now - mLastSeen >= SilenceTimeout) {
    mStopped = false;
  }
  mLastSeen = now;

  if (apiName == EVT_SIMULATION_START) {
    mStopped = false;
    return Begin();
  }
  // The hook sends MissionTime from the load screen on, with model time 0
  // until the simulation runs; above 0 with no mission running means
  // OpenKneeboard started mid-mission.
  if (apiName == EVT_MISSION_TIME && !mRunning && !mStopped) {
    const auto json = nlohmann::json::parse(value, nullptr, false);
    if (
      json.is_object() && json.contains("secondsSinceStart")
      && json.at("secondsSinceStart").is_number()
      && json.at("secondsSinceStart").get<double>() > 0) {
      return Begin();
    }
    return Change::None;
  }
  if (apiName == EVT_SIMULATION_STOP) {
    mStopped = true;
    if (!mRunning) {
      return Change::None;
    }
    mRunning = false;
    mPaused = false;
    return Change::Ended;
  }
  if (apiName == EVT_SIMULATION_PAUSE) {
    mPaused = true;
  } else if (apiName == EVT_SIMULATION_RESUME) {
    mPaused = false;
  }
  return Change::None;
}

PluginMission::Change PluginMission::OnTick(Clock::time_point now) {
  if (mRunning && !mPaused && now - mLastSeen >= SilenceTimeout) {
    mRunning = false;
    return Change::Ended;
  }
  return Change::None;
}

}// namespace OpenKneeboard

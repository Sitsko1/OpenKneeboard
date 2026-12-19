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
  Clock::time_point now) {
  if (!apiName.starts_with("dcs/")) {
    return Change::None;
  }
  mLastSeen = now;

  if (apiName == EVT_SIMULATION_START) {
    return Begin();
  }
  if (apiName == EVT_MISSION_TIME && !mRunning) {
    return Begin();
  }
  if (apiName == EVT_SIMULATION_STOP) {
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

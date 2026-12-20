// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <OpenKneeboard/Plugin.hpp>

#include <map>
#include <set>
#include <string>
#include <vector>

namespace OpenKneeboard {

struct PluginSchedule {
  std::set<std::string> mRun;// plugin IDs to run now
  std::set<std::string> mApprovalNeeded;// assigned to a tab, not covered
};

// A plugin is "assigned" if it has a component and one of its tab types is in
// `activeTabTypeIDs`. Assigned plugins not covered by their stored approval
// need approval; covered ones run only while a mission runs and the plugin has
// not been stopped by a fault this mission.
PluginSchedule SchedulePluginBackends(
  const std::vector<Plugin>& installed,
  const std::set<std::string>& activeTabTypeIDs,
  const std::map<std::string, Plugin::Permissions>& approvals,
  bool missionRunning,
  const std::set<std::string>& stoppedThisMission);

}// namespace OpenKneeboard

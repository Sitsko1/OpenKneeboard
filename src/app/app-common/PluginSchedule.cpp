// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/PluginApproval.hpp>
#include <OpenKneeboard/PluginSchedule.hpp>

#include <algorithm>

namespace OpenKneeboard {

PluginSchedule SchedulePluginBackends(
  const std::vector<Plugin>& installed,
  const std::set<std::string>& activeTabTypeIDs,
  const std::map<std::string, Plugin::Permissions>& approvals,
  bool missionRunning,
  const std::set<std::string>& stoppedThisMission) {
  PluginSchedule ret;
  for (const auto& plugin: installed) {
    if (!plugin.HasComponent()) {
      continue;
    }
    const bool assigned = std::ranges::any_of(
      plugin.mTabTypes,
      [&](const auto& t) { return activeTabTypeIDs.contains(t.mID); });
    if (!assigned) {
      continue;
    }
    const auto approval = approvals.find(plugin.mID);
    if (
      approval == approvals.end()
      || !IsCoveredBy(plugin.mPermissions, approval->second)) {
      ret.mApprovalNeeded.insert(plugin.mID);
      continue;
    }
    if (missionRunning && !stoppedThisMission.contains(plugin.mID)) {
      ret.mRun.insert(plugin.mID);
    }
  }
  return ret;
}

}// namespace OpenKneeboard

// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/PluginSchedule.hpp>

#include <gtest/gtest.h>

using namespace OpenKneeboard;
using Permissions = Plugin::Permissions;
using NetHttp = Permissions::NetHttp;
using IDs = std::set<std::string>;

namespace {
Plugin MakePlugin(
  bool component = true,
  Permissions permissions = {},
  std::vector<std::string> tabTypes = {"t"}) {
  Plugin p;
  p.mID = "p";
  if (component) {
    p.mComponent = Plugin::Component {"g.wasm"};
  }
  p.mPermissions = std::move(permissions);
  for (auto&& id: tabTypes) {
    p.mTabTypes.push_back({.mID = std::move(id)});
  }
  return p;
}

const std::map<std::string, Permissions> Approved {{"p", {}}};
}// namespace

TEST(PluginSchedule, V1PluginNeverRuns) {
  const auto s =
    SchedulePluginBackends({MakePlugin(false)}, {"t"}, Approved, true, {});
  EXPECT_TRUE(s.mRun.empty());
  EXPECT_TRUE(s.mApprovalNeeded.empty());
}

TEST(PluginSchedule, UnassignedPluginDoesNotRun) {
  const auto s = SchedulePluginBackends({MakePlugin()}, {"x"}, {}, true, {});
  EXPECT_TRUE(s.mRun.empty());
  EXPECT_TRUE(s.mApprovalNeeded.empty());
}

TEST(PluginSchedule, ApprovedAssignedPluginRuns) {
  const auto s =
    SchedulePluginBackends({MakePlugin()}, {"t"}, Approved, true, {});
  EXPECT_EQ(s.mRun, IDs {"p"});
  EXPECT_TRUE(s.mApprovalNeeded.empty());
}

TEST(PluginSchedule, UnapprovedNeedsApproval) {
  const auto s = SchedulePluginBackends({MakePlugin()}, {"t"}, {}, true, {});
  EXPECT_TRUE(s.mRun.empty());
  EXPECT_EQ(s.mApprovalNeeded, IDs {"p"});
}

TEST(PluginSchedule, NarrowerApprovalNeedsApproval) {
  const auto s = SchedulePluginBackends(
    {MakePlugin(true, {.mNetHttp = NetHttp {{"a", "b"}}})},
    {"t"},
    {{"p", {.mNetHttp = NetHttp {{"a"}}}}},
    true,
    {});
  EXPECT_TRUE(s.mRun.empty());
  EXPECT_EQ(s.mApprovalNeeded, IDs {"p"});
}

TEST(PluginSchedule, NothingRunsOutsideMission) {
  const auto covered =
    SchedulePluginBackends({MakePlugin()}, {"t"}, Approved, false, {});
  EXPECT_TRUE(covered.mRun.empty());
  const auto unapproved =
    SchedulePluginBackends({MakePlugin()}, {"t"}, {}, false, {});
  EXPECT_EQ(unapproved.mApprovalNeeded, IDs {"p"});
}

TEST(PluginSchedule, StoppedPluginStaysStopped) {
  const auto s =
    SchedulePluginBackends({MakePlugin()}, {"t"}, Approved, true, {"p"});
  EXPECT_TRUE(s.mRun.empty());
}

TEST(PluginSchedule, OneEntryForManyTabs) {
  const auto s = SchedulePluginBackends(
    {MakePlugin(true, {}, {"t", "u"})}, {"t", "u"}, Approved, true, {});
  EXPECT_EQ(s.mRun, IDs {"p"});
}

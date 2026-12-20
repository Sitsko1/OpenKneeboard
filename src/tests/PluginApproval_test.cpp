// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/AppSettings.hpp>
#include <OpenKneeboard/PluginApproval.hpp>
#include <OpenKneeboard/json.hpp>

#include <gtest/gtest.h>

using namespace OpenKneeboard;
using Permissions = Plugin::Permissions;
using NetHttp = Permissions::NetHttp;

TEST(PluginApproval, EmptyDeclaredAlwaysCovered) {
  EXPECT_TRUE(IsCoveredBy({}, {}));
  EXPECT_TRUE(IsCoveredBy({}, {.mUITab = true, .mNetHttp = NetHttp {{"a"}}}));
}

TEST(PluginApproval, FlagNotApprovedNotCovered) {
  EXPECT_FALSE(IsCoveredBy({.mSimDcsRead = true}, {.mUITab = true}));
  EXPECT_FALSE(IsCoveredBy({.mStoragePluginDir = true}, {}));
}

TEST(PluginApproval, ExtraHostNotCovered) {
  EXPECT_FALSE(IsCoveredBy(
    {.mNetHttp = NetHttp {{"a", "b"}}}, {.mNetHttp = NetHttp {{"a"}}}));
  EXPECT_FALSE(IsCoveredBy({.mNetHttp = NetHttp {{"a"}}}, {}));
}

TEST(PluginApproval, SubsetCovered) {
  EXPECT_TRUE(IsCoveredBy(
    {.mUITab = true, .mNetHttp = NetHttp {{"a"}}},
    {.mUITab = true,
     .mNetHttp = NetHttp {{"b", "a"}},
     .mSimDcsRead = true}));
}

TEST(PluginApproval, DeclaredEmptyNetHttpNeedsApproval) {
  const Permissions declared {.mNetHttp = NetHttp {}};
  EXPECT_FALSE(IsCoveredBy(declared, {}));
  EXPECT_TRUE(IsCoveredBy(declared, {.mNetHttp = NetHttp {}}));
  const auto added = NewPermissions(declared, {});
  ASSERT_TRUE(added.mNetHttp.has_value());
  EXPECT_TRUE(added.mNetHttp->mHosts.empty());
  EXPECT_FALSE(NewPermissions(declared, {.mNetHttp = NetHttp {}}).mNetHttp);
}

TEST(PluginApproval, NewPermissionsListsOnlyAdditions) {
  const Permissions approved {.mUITab = true, .mNetHttp = NetHttp {{"a"}}};
  const Permissions declared {
    .mUITab = true,
    .mNetHttp = NetHttp {{"a", "b"}},
    .mSimDcsRead = true,
  };
  const Permissions expected {.mNetHttp = NetHttp {{"b"}}, .mSimDcsRead = true};
  EXPECT_EQ(NewPermissions(declared, approved), expected);
  EXPECT_EQ(NewPermissions(declared, declared), Permissions {});
}

TEST(PluginApproval, OldSettingsLoadWithoutApprovals) {
  const nlohmann::json old {{"LastRunVersion", "1.2.3"}};
  const auto settings = old.get<AppSettings>();
  EXPECT_TRUE(settings.mPluginApprovals.empty());
  const nlohmann::json out = settings;
  EXPECT_FALSE(out.contains("PluginApprovals")) << out.dump();
}

TEST(PluginApproval, ApprovalsRoundTripExactly) {
  AppSettings settings;
  settings.mPluginApprovals["full"] = {
    .mUITab = true,
    .mStoragePluginDir = true,
    .mNetHttp = NetHttp {{"a.example", "b.example"}},
    .mSimDcsRead = true,
  };
  settings.mPluginApprovals["http-only-empty"] = {.mNetHttp = NetHttp {}};
  const nlohmann::json j = settings;
  const auto back = j.get<AppSettings>();
  EXPECT_EQ(back.mPluginApprovals, settings.mPluginApprovals) << j.dump();
}

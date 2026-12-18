// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/PluginInstallText.hpp>

#include <gtest/gtest.h>

using namespace OpenKneeboard;
using Permissions = Plugin::Permissions;
using NetHttp = Permissions::NetHttp;

TEST(PluginInstallText, ComponentPathAccepted) {
  EXPECT_EQ(NormalizePluginComponentPath("plugin.wasm"), "plugin.wasm");
  EXPECT_EQ(NormalizePluginComponentPath("a\\b/c.wasm"), "a/b/c.wasm");
  EXPECT_EQ(NormalizePluginComponentPath("a..b/c.wasm"), "a..b/c.wasm");
}

TEST(PluginInstallText, ComponentPathRefused) {
  for (const auto bad: {
         "",
         "/x.wasm",
         "\\x.wasm",
         "C:/x.wasm",
         "c:\\x.wasm",
         "..",
         "../x.wasm",
         "a/../x.wasm",
         "a\\..\\x.wasm",
         "a/..",
       }) {
    EXPECT_FALSE(NormalizePluginComponentPath(bad)) << bad;
  }
}

TEST(PluginInstallText, LinesInOrder) {
  const auto lines = PermissionLines({
    .mUITab = true,
    .mStoragePluginDir = true,
    .mNetHttp = NetHttp {{"a.example", "b.example"}},
    .mSimDcsRead = true,
  });
  ASSERT_EQ(lines.size(), 4);
  EXPECT_EQ(lines[0], "Exchange messages with its own kneeboard pages");
  EXPECT_EQ(lines[1], "Store its own files on this computer");
  EXPECT_EQ(lines[2], "Connect to: a.example, b.example");
  EXPECT_EQ(
    lines[3], "Read your aircraft, position, fuel, route and messages from DCS");
}

TEST(PluginInstallText, OnlyDeclaredLines) {
  EXPECT_TRUE(PermissionLines({}).empty());
  EXPECT_EQ(PermissionLines({.mSimDcsRead = true}).size(), 1);
}

TEST(PluginInstallText, NoPermissionsText) {
  EXPECT_EQ(
    DescribePermissions({}), "This plugin doesn't ask for any permissions.");
  EXPECT_EQ(
    DescribePermissions({.mUITab = true, .mStoragePluginDir = true}),
    "Exchange messages with its own kneeboard pages\n"
    "Store its own files on this computer");
}

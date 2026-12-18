// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/PluginInstallText.hpp>

#include <gtest/gtest.h>

#include <string_view>
#include <vector>

using namespace OpenKneeboard;
using Permissions = Plugin::Permissions;
using NetHttp = Permissions::NetHttp;

TEST(PluginInstallText, ComponentPathAccepted) {
  EXPECT_EQ(NormalizePluginComponentPath("plugin.wasm"), "plugin.wasm");
  EXPECT_EQ(NormalizePluginComponentPath("a\\b/c.wasm"), "a/b/c.wasm");
  EXPECT_EQ(NormalizePluginComponentPath("a..b/c.wasm"), "a..b/c.wasm");
  EXPECT_EQ(
    NormalizePluginComponentPath("assets/my image-1.png"),
    "assets/my image-1.png");
}

TEST(PluginInstallText, ComponentPathRefused) {
  for (const std::string_view bad: std::vector<std::string_view> {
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
         "a/./..",
         "./v2.json",
         "a//b",
         "plugin.wasm::$DATA",
         "a:b",
         "\xC3\xA9.wasm",
         "PLUGIN~1.WAS",
         "CON",
         "nul.txt",
         "com1.json",
         "lpt9",
         "..foo",
         ".hidden",
         "a./b.wasm",
         "pages/",
         std::string_view {"a\0b.wasm", 8},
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

TEST(PluginInstallText, ZipNamesClean) {
  EXPECT_FALSE(ValidatePluginZipEntryNames(
    {"v2.json",
     "plugin.wasm",
     "pages/",
     "pages/index.html",
     "assets/my image-1.png",
     "sub\\a.html"}));
  EXPECT_FALSE(ValidatePluginZipEntryNames({}));
}

TEST(PluginInstallText, ZipNamesRefused) {
  using V = std::vector<std::string>;
  for (const auto& bad: {
         V {"a.wasm", "a.wasm"},
         V {"plugin.wasm", "Plugin.WASM"},
         V {"plugin.wasm", "plugin.wasm."},
         V {"plugin.wasm", "plugin.wasm "},
         V {"d/plugin.wasm", "D\\plugin.wasm"},
         V {"d/x", "d/./x"},
         V {"../x"},
         V {"a/../x"},
         V {"a\\..\\x"},
         V {".. /x"},
         V {"/x"},
         V {"\\x"},
         V {"C:/x"},
         V {"c:\\x"},
         V {std::string {"a\0b", 3}},
         V {""},
         V {"./v2.json"},
         V {"a//b"},
         V {"plugin.wasm::$DATA"},
         V {"a:b"},
         V {"\xC3\xA9.wasm"},
         V {"PLUGIN~1.WAS"},
         V {"CON"},
         V {"nul.txt"},
         V {"com1.json"},
         V {"lpt9"},
         V {"..foo"},
         V {"pages/", "Pages"},
         V {"con .txt"},
         V {"a", "a/b"},
       }) {
    EXPECT_TRUE(ValidatePluginZipEntryNames(bad)) << bad.front();
  }
}

TEST(PluginInstallText, FindZipEntry) {
  const std::vector<std::string> names {
    "V2.JSON", "pages/", "Pages/Index.html", "bad~1.txt"};
  EXPECT_EQ(FindPluginZipEntry(names, "v2.json"), 0u);
  EXPECT_EQ(FindPluginZipEntry(names, "pages\\index.html"), 2u);
  EXPECT_FALSE(FindPluginZipEntry(names, "v1.json"));
  EXPECT_FALSE(FindPluginZipEntry(names, "bad~1.txt"));
  EXPECT_FALSE(FindPluginZipEntry(names, "../v2.json"));
}

TEST(PluginInstallText, LooseNamesAccepted) {
  for (const auto& name: std::vector<std::string> {
         "__MACOSX/._index.html",
         ".DS_Store",
         "icon (1).png",
         "logo@2x.png",
         "\xC3\x9C" "bersicht.html",
         "vendors~main.chunk.js",
         "dir/",
         "a\\b.txt",
       }) {
    EXPECT_FALSE(ValidatePluginZipEntryNames({name}, PluginZipNameMode::Loose))
      << name;
  }
}

TEST(PluginInstallText, LooseNamesRefused) {
  for (const auto& name: std::vector<std::string> {
         "../x",
         "a/../x",
         "a\\..\\x",
         ".. /x",
         "/x",
         "\\x",
         "C:x",
         "a:b",
         "v2.json::$DATA",
         std::string {"a\0b", 3},
         "",
       }) {
    EXPECT_TRUE(ValidatePluginZipEntryNames({name}, PluginZipNameMode::Loose))
      << name;
  }
}

TEST(PluginInstallText, ManifestChoice) {
  const auto alone = FindPluginZipManifest({"./V2.JSON.", "x"}, "v2.json");
  ASSERT_TRUE(alone);
  EXPECT_EQ(*alone, 0u);
  EXPECT_FALSE(*FindPluginZipManifest({"v1.json"}, "v2.json"));
  EXPECT_FALSE(FindPluginZipManifest({"v2.json", "V2.json"}, "v2.json"));
  EXPECT_FALSE(FindPluginZipManifest({"v2.json", "//./v2.json "}, "v2.json")
                 .has_value());
  EXPECT_EQ(*FindPluginZipManifest({"dir/v2.json", "v2.json"}, "v2.json"), 1u);
}

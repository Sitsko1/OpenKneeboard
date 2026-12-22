// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/KneeboardApps.hpp>
#include <OpenKneeboard/NewInstallation.hpp>

#include <OpenKneeboard/json.hpp>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

using namespace OpenKneeboard;

TEST(ViewsSettings, ExistingFileIsUnchanged) {
  const auto json = nlohmann::json::parse(R"({
    "AppWindowMode": "Independent",
    "Views": [
      {
        "DefaultTabID": "{11111111-1111-1111-1111-111111111111}",
        "Guid": "{aaaaaaaa-1111-1111-1111-111111111111}",
        "Name": "Kneeboard 1",
        "VR": {
          "Config": {"ZoomScale": 3.0},
          "Enabled": true,
          "Type": "Independent"
        }
      },
      {
        "Guid": "{aaaaaaaa-2222-2222-2222-222222222222}",
        "Name": "Mirror",
        "VR": {
          "Enabled": false,
          "MirrorOf": "{aaaaaaaa-1111-1111-1111-111111111111}",
          "Type": "HorizontalMirror"
        }
      }
    ]
  })");
  EXPECT_EQ(nlohmann::json(json.get<ViewsSettings>()), json);
}

TEST(ViewsSettings, NoKneeboardsSurvivesSaveAndLoad) {
  ViewsSettings v;
  v.mViews.clear();
  EXPECT_TRUE(nlohmann::json(v).get<ViewsSettings>().mViews.empty());
}

TEST(ViewsSettings, KneeboardAppsRoundTrip) {
  const auto json = nlohmann::json::parse(R"({
    "Kneeboards": [
      {
        "Apps": ["{11111111-1111-1111-1111-111111111111}"],
        "CycleAllApps": false,
        "ID": "{aaaaaaaa-1111-1111-1111-111111111111}"
      },
      {"ID": "{aaaaaaaa-2222-2222-2222-222222222222}"}
    ],
    "RemovedApps": [{"ID": "x", "Bookmarks": [], "Settings": {"a": 1}}]
  })");
  const auto v = json.get<KneeboardAppsSettings>();
  ASSERT_EQ(v.mKneeboards.size(), 2);
  EXPECT_FALSE(v.mKneeboards[0].mCycleAllApps);
  EXPECT_EQ(v.mKneeboards[0].mApps.size(), 1);
  EXPECT_TRUE(v.mKneeboards[1].mCycleAllApps);
  EXPECT_EQ(nlohmann::json(v), json);
  EXPECT_EQ(nlohmann::json(v).get<KneeboardAppsSettings>(), v);
  EXPECT_EQ(
    nlohmann::json::object().get<KneeboardAppsSettings>(),
    KneeboardAppsSettings {});
}

TEST(NewInstallation, OnlyUntilTheFirstSave) {
  const auto dir = std::filesystem::temp_directory_path()
    / std::format("OpenKneeboard-Tests-{}", random_guid());
  EXPECT_TRUE(IsNewInstallation(dir)) << "missing";

  std::filesystem::create_directories(dir);
  EXPECT_TRUE(IsNewInstallation(dir)) << "empty";

  std::ofstream(dir / "Profiles.json") << "{}";
  EXPECT_TRUE(IsNewInstallation(dir)) << "only Profiles.json";

  std::filesystem::create_directory(dir / "Profiles");
  EXPECT_FALSE(IsNewInstallation(dir)) << "Profiles folder";
  std::filesystem::remove(dir / "Profiles");

  std::ofstream(dir / "Settings.json") << "{}";
  EXPECT_FALSE(IsNewInstallation(dir)) << "legacy Settings.json";

  std::filesystem::remove_all(dir);
}

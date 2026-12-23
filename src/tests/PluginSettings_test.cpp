// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/Plugin.hpp>
#include <OpenKneeboard/PluginSettings.hpp>

#include <OpenKneeboard/json.hpp>

#include <gtest/gtest.h>

#include <filesystem>
#include <format>
#include <fstream>

using namespace OpenKneeboard;
using TabType = Plugin::TabType;
using Setting = Plugin::TabType::Setting;
using json = nlohmann::json;

namespace {

json LoadManifest() {
  const auto path =
    std::filesystem::path {OKB_TEST_DATA_DIR} / "plugin-v2-settings.json";
  std::ifstream f(path);
  EXPECT_TRUE(f.is_open()) << path;
  return json::parse(f);
}

TabType LoadTabType() { return LoadManifest().get<Plugin>().mTabTypes.at(0); }

/// The plugin as parsed with `settings` as its tab type's "Settings"
Plugin PluginWithSettings(const json& settings) {
  auto j = LoadManifest();
  j["TabTypes"][0]["Settings"] = settings;
  return j.get<Plugin>();
}

TabType WithSettings(const json& settings) {
  return PluginWithSettings(settings).mTabTypes.at(0);
}

json TextSetting(const std::string& id, const std::string& def = "") {
  return {{"ID", id}, {"Name", "N"}, {"Type", "Text"}, {"Default", def}};
}

json ChoiceSetting(
  const std::string& id,
  const std::string& def,
  const json& choices) {
  return {
    {"ID", id},
    {"Name", "N"},
    {"Type", "Choice"},
    {"Default", def},
    {"Choices", choices},
  };
}

json Choice(const std::string& value) {
  return {{"Value", value}, {"Name", "N"}};
}

void ExpectRefused(const json& settings, std::string_view naming) {
  const auto error = ValidatePluginSettings(WithSettings(settings));
  ASSERT_TRUE(error.has_value()) << settings.dump();
  EXPECT_NE(error->find(naming), std::string::npos) << *error;
  // The app, too
  EXPECT_NE(error->find("Map"), std::string::npos) << *error;
}

/// Installing writes the plugin out and parses it again, and refuses it with
/// an unhelpful message if that's not the same plugin
void ExpectRoundTripsAndRefused(const json& setting, std::string_view naming) {
  SCOPED_TRACE(setting.dump());
  Plugin plugin;
  ASSERT_NO_THROW(plugin = PluginWithSettings(json::array({setting})));
  EXPECT_EQ(json(plugin).get<Plugin>(), plugin);
  ExpectRefused(json::array({setting}), naming);
}

/// `count` characters of two bytes each
std::string Characters(std::size_t count) {
  std::string ret;
  for (std::size_t i = 0; i < count; ++i) {
    ret += "\xC3\xA9";
  }
  return ret;
}

const std::string DefaultURL {"https://tiles.invalid/{z}/{x}/{y}.png"};

}// namespace

TEST(PluginSettings, ParsesEveryField) {
  const auto tab = LoadTabType();
  ASSERT_EQ(tab.mSettings.size(), 2);
  const auto& url = tab.mSettings[0];
  EXPECT_EQ(url.mID, "url");
  EXPECT_EQ(url.mName, "Tile server URL");
  EXPECT_EQ(url.mDescription, "Where map tiles come from");
  EXPECT_EQ(url.mType, Setting::Type::Text);
  EXPECT_EQ(url.mDefault, DefaultURL);
  EXPECT_TRUE(url.mChoices.empty());
  const auto& zoom = tab.mSettings[1];
  EXPECT_EQ(zoom.mID, "zoom");
  EXPECT_EQ(zoom.mName, "Zoom when opened");
  EXPECT_EQ(zoom.mDescription, "");
  EXPECT_EQ(zoom.mType, Setting::Type::Choice);
  EXPECT_EQ(zoom.mDefault, "10");
  ASSERT_EQ(zoom.mChoices.size(), 2);
  EXPECT_EQ(zoom.mChoices[0].mValue, "8");
  EXPECT_EQ(zoom.mChoices[0].mName, "Far");
}

TEST(PluginSettings, ManifestRoundTrips) {
  const auto original = LoadManifest().get<Plugin>();
  const json j = original;
  EXPECT_EQ(j.get<Plugin>(), original) << j.dump(2);
}

TEST(PluginSettings, NoSettingsIsFine) {
  for (const auto& settings: {json(nullptr), json::array()}) {
    const auto tab = WithSettings(settings);
    EXPECT_TRUE(tab.mSettings.empty());
    EXPECT_FALSE(ValidatePluginSettings(tab));
  }
}

TEST(PluginSettings, AcceptsTheDataFile) {
  EXPECT_EQ(ValidatePluginSettings(LoadTabType()), std::nullopt);
}

TEST(PluginSettings, AcceptsTheMovingMapSample) {
  const auto path = std::filesystem::path {OKB_TEST_DATA_DIR}
    / "../../../plugins/moving-map/v2.json";
  std::ifstream f(path);
  ASSERT_TRUE(f.is_open()) << path;
  const auto tab = json::parse(f).get<Plugin>().mTabTypes.at(0);
  EXPECT_EQ(ValidatePluginSettings(tab), std::nullopt);
  EXPECT_EQ(
    ResolvePluginSettings(tab, nullptr),
    (json {{"tileUrl", ""}, {"zoom", "50"}, {"grid", "10000"}}));
}

TEST(PluginSettings, RefusesBadSettings) {
  ExpectRefused(json::array({TextSetting("dup"), TextSetting("dup")}), "dup");
  ExpectRefused(json::array({TextSetting("a"), TextSetting("")}), "2");
  auto noName = TextSetting("noname");
  noName["Name"] = "";
  ExpectRefused(json::array({noName}), "noname");
  noName.erase("Name");
  ExpectRefused(json::array({noName}), "noname");
  auto unknown = TextSetting("odd");
  unknown["Type"] = "Number";
  ExpectRefused(json::array({unknown}), "odd");
  ExpectRefused(
    json::array({ChoiceSetting("none", "", json::array())}), "none");
  ExpectRefused(
    json::array({ChoiceSetting("twice", "a", {Choice("a"), Choice("a")})}),
    "twice");
  ExpectRefused(
    json::array({ChoiceSetting("unlisted", "b", json::array({Choice("a")}))}),
    "unlisted");
  ExpectRefused(json::array({TextSetting("long", Characters(2049))}), "long");
  EXPECT_FALSE(ValidatePluginSettings(
    WithSettings(json::array({TextSetting("long", Characters(2048))}))));
}

TEST(PluginSettings, RefusesMoreThan32) {
  auto settings = json::array();
  for (int i = 0; i < 32; ++i) {
    settings.push_back(TextSetting(std::format("s{}", i)));
  }
  EXPECT_FALSE(ValidatePluginSettings(WithSettings(settings)));
  settings.push_back(TextSetting("s32"));
  ExpectRefused(settings, "32");
}

TEST(PluginSettings, WrongJSONTypesAreRefusedWithoutThrowing) {
  const json wrong[] = {
    nullptr,
    true,
    5,
    1.5,
    "text",
    json::object(),
    json::array({1}),
  };
  const auto roundTrips = [](const json& settings) {
    const auto plugin = PluginWithSettings(settings);
    EXPECT_EQ(json(plugin).get<Plugin>(), plugin) << settings.dump();
  };
  for (const auto& value: wrong) {
    SCOPED_TRACE(value.dump());
    for (const auto& key: {"ID", "Name", "Type", "Default", "Description"}) {
      SCOPED_TRACE(key);
      auto setting = TextSetting("x");
      setting[key] = value;
      const bool allowed = (std::string_view {key} == "Description"
                            && (value.is_null() || value.is_string()))
        || (std::string_view {key} != "Type" && value.is_string());
      ASSERT_NO_THROW(roundTrips(json::array({setting})));
      EXPECT_EQ(
        !ValidatePluginSettings(WithSettings(json::array({setting}))), allowed);
    }
    for (const auto& key: {"Value", "Name"}) {
      auto choice = Choice("a");
      choice[key] = value;
      const auto setting =
        ChoiceSetting("x", "a", json::array({Choice("a"), choice}));
      ASSERT_NO_THROW(roundTrips(json::array({setting})));
      if (!value.is_string()) {
        ExpectRoundTripsAndRefused(setting, "`x`");
      }
    }
    ASSERT_NO_THROW(roundTrips(json::array({ChoiceSetting("x", "a", value)})));
    ExpectRoundTripsAndRefused(ChoiceSetting("x", "a", value), "`x`");
    // As "Settings" itself, or as one of them
    ASSERT_NO_THROW(roundTrips(value));
    EXPECT_EQ(!ValidatePluginSettings(WithSettings(value)), value.is_null());
    ASSERT_NO_THROW(roundTrips(json::array({value})));
    ExpectRoundTripsAndRefused(value, "`1`");
  }
}

TEST(PluginSettings, BrokenChoiceSettingsAreNamed) {
  const auto valid = ChoiceSetting("x", "a", json::array({Choice("a")}));
  ASSERT_FALSE(ValidatePluginSettings(WithSettings(json::array({valid}))));

  for (const auto& key: {"ID", "Name", "Default", "Description"}) {
    // Without an ID, it can only be named by its position
    const auto naming = std::string_view {key} == "ID" ? "`1`" : "`x`";
    auto setting = valid;
    setting[key] = 5;
    ExpectRoundTripsAndRefused(setting, naming);
    if (std::string_view {key} != "Description") {
      setting.erase(key);
      ExpectRoundTripsAndRefused(setting, naming);
    }
  }
  for (const auto& key: {"Value", "Name"}) {
    auto setting = valid;
    setting["Choices"].push_back(Choice("b"));
    setting["Choices"][1][key] = 5;
    ExpectRoundTripsAndRefused(setting, "`x`");
    setting["Choices"][1].erase(key);
    ExpectRoundTripsAndRefused(setting, "`x`");
  }
}

TEST(PluginSettings, LoadingNamesSettingsByTheirPositionInTheManifest) {
  auto tab = WithSettings(
    json::array({TextSetting("a"), 5, TextSetting("a"), TextSetting("")}));
  const auto errors = DropInvalidPluginSettings(tab);
  ASSERT_EQ(errors.size(), 3);
  EXPECT_NE(errors[0].find("Setting `2`"), std::string::npos) << errors[0];
  EXPECT_NE(errors[2].find("Setting `4`"), std::string::npos) << errors[2];
}

TEST(PluginSettings, LoadingDropsOnlyBadSettings) {
  auto settings = json::array({
    TextSetting("good", "1"),
    5,
    TextSetting("good", "2"),
    ChoiceSetting("bad", "b", json::array({Choice("a")})),
  });
  for (int i = 0; i < 40; ++i) {
    settings.push_back(TextSetting(std::format("s{}", i)));
  }
  auto tab = WithSettings(settings);
  const auto errors = DropInvalidPluginSettings(tab);
  EXPECT_EQ(errors.size(), 3 + 9);
  ASSERT_EQ(tab.mSettings.size(), 32);
  EXPECT_EQ(tab.mSettings[0].mID, "good");
  EXPECT_EQ(tab.mSettings[0].mDefault, "1");
  EXPECT_EQ(tab.mSettings[1].mID, "s0");
  EXPECT_FALSE(ValidatePluginSettings(tab));
}

TEST(PluginSettings, ValidValues) {
  const auto tab = LoadTabType();
  const auto& url = tab.mSettings[0];
  const auto& zoom = tab.mSettings[1];
  EXPECT_TRUE(IsValidSettingValue(url, ""));
  EXPECT_TRUE(IsValidSettingValue(url, Characters(2048)));
  EXPECT_FALSE(IsValidSettingValue(url, Characters(2049)));
  EXPECT_FALSE(IsValidSettingValue(url, 5));
  EXPECT_FALSE(IsValidSettingValue(url, nullptr));
  EXPECT_FALSE(IsValidSettingValue(url, json::array({"a"})));
  // Invalid UTF-8 can't be saved
  EXPECT_FALSE(IsValidSettingValue(url, std::string {"a\xFF"}));
  EXPECT_FALSE(IsValidSettingValue(url, std::string {"\xC3"}));
  EXPECT_FALSE(IsValidSettingValue(url, std::string {"\xED\xA0\x80"}));
  EXPECT_TRUE(IsValidSettingValue(zoom, "8"));
  EXPECT_FALSE(IsValidSettingValue(zoom, "9"));
  EXPECT_FALSE(IsValidSettingValue(zoom, "Far"));
  EXPECT_FALSE(IsValidSettingValue(zoom, 8));
  EXPECT_FALSE(IsValidSettingValue(Setting {}, ""));
}

TEST(PluginSettings, Resolves) {
  const auto tab = LoadTabType();
  const json defaults {{"url", DefaultURL}, {"zoom", "10"}};
  for (const auto& stored:
       {json::object(), json(nullptr), json(5), json("x"), json::array({1})}) {
    EXPECT_EQ(ResolvePluginSettings(tab, stored), defaults) << stored.dump();
  }
  EXPECT_EQ(ResolvePluginSettings(tab, {{"url", 5}, {"zoom", "9"}}), defaults);
  EXPECT_EQ(
    ResolvePluginSettings(tab, {{"zoom", "8"}, {"gone", "x"}}),
    (json {{"url", DefaultURL}, {"zoom", "8"}}));
  EXPECT_EQ(ResolvePluginSettings(TabType {}, {{"a", "b"}}), json::object());
}

TEST(PluginSettings, StoresOnlyWhatDiffersFromTheDefault) {
  const auto tab = LoadTabType();
  json stored;
  EXPECT_FALSE(SetPluginSetting(tab, stored, "zoom", "10"));
  EXPECT_EQ(stored, nullptr);
  EXPECT_TRUE(SetPluginSetting(tab, stored, "zoom", "8"));
  EXPECT_EQ(stored, (json {{"zoom", "8"}}));
  EXPECT_FALSE(SetPluginSetting(tab, stored, "zoom", "8"));
  EXPECT_TRUE(SetPluginSetting(tab, stored, "zoom", "10"));
  // Nothing left: Tabs.json is as if it had never been set
  EXPECT_EQ(stored, nullptr);
}

TEST(PluginSettings, SetIgnoresInvalidAndUndeclared) {
  const auto tab = LoadTabType();
  const json original {{"zoom", "9"}, {"gone", 5}};
  auto stored = original;
  EXPECT_FALSE(SetPluginSetting(tab, stored, "zoom", "11"));
  EXPECT_FALSE(SetPluginSetting(tab, stored, "zoom", 8));
  EXPECT_FALSE(SetPluginSetting(tab, stored, "gone", "x"));
  EXPECT_FALSE(SetPluginSetting(tab, stored, "new", "x"));
  EXPECT_EQ(stored, original);
}

TEST(PluginSettings, KeepsWhatItDoesNotUnderstand) {
  const auto tab = LoadTabType();
  json stored {{"zoom", "9"}, {"gone", {{"deep", 1}}}};
  // Another setting changes: the invalid and the undeclared values stay
  EXPECT_TRUE(SetPluginSetting(tab, stored, "url", "u"));
  EXPECT_EQ(
    stored, (json {{"zoom", "9"}, {"gone", {{"deep", 1}}}, {"url", "u"}}));
  // Setting the invalid one, even to the default, replaces it
  EXPECT_TRUE(SetPluginSetting(tab, stored, "zoom", "10"));
  EXPECT_TRUE(SetPluginSetting(tab, stored, "url", DefaultURL));
  EXPECT_EQ(stored, (json {{"gone", {{"deep", 1}}}}));
}

TEST(PluginSettings, SetReplacesStoredThatIsNotAnObject) {
  const auto tab = LoadTabType();
  json stored = 5;
  EXPECT_FALSE(SetPluginSetting(tab, stored, "zoom", "10"));
  EXPECT_EQ(stored, 5);
  EXPECT_TRUE(SetPluginSetting(tab, stored, "zoom", "8"));
  EXPECT_EQ(stored, (json {{"zoom", "8"}}));
}

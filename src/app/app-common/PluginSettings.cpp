// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/PluginInstallText.hpp>
#include <OpenKneeboard/PluginSettings.hpp>

#include <OpenKneeboard/utf8.hpp>

#include <algorithm>
#include <format>
#include <utility>

namespace OpenKneeboard {

namespace {

using Setting = Plugin::TabType::Setting;

constexpr std::size_t MaxSettings = 32;
constexpr std::size_t MaxTextCharacters = 2048;

}// namespace

std::optional<std::string> ValidatePluginSettings(const Plugin::TabType& tab) {
  const auto app = PluginDisplayText(tab.mName.empty() ? tab.mID : tab.mName);
  if (tab.mSettings.size() > MaxSettings) {
    return std::format(
      _("App `{}` has {} settings; the limit is {}"),
      app,
      tab.mSettings.size(),
      MaxSettings);
  }

  for (std::size_t i = 0; i < tab.mSettings.size(); ++i) {
    const auto& setting = tab.mSettings[i];
    // By position if there's no ID to name it with
    const auto name = setting.mID.empty() ? std::to_string(i + 1)
                                          : PluginDisplayText(setting.mID);
    const auto error = [&](const char* problem) {
      return std::format(_("Setting `{}` of app `{}` {}"), name, app, problem);
    };

    if (setting.mType == Setting::Type::Invalid) {
      return error(
        _("has an unknown type, or a value that's missing or isn't text"));
    }
    if (setting.mID.empty() || setting.mName.empty()) {
      return error(_("must have an ID and a name"));
    }
    if (
      std::ranges::contains(
        tab.mSettings.begin(),
        tab.mSettings.begin() + i,
        setting.mID,
        &Setting::mID)) {
      return error(_("has the same ID as another setting"));
    }
    if (setting.mType == Setting::Type::Choice) {
      if (setting.mChoices.empty()) {
        return error(_("has no choices"));
      }
      std::vector<std::string_view> values;
      for (const auto& choice: setting.mChoices) {
        values.push_back(choice.mValue);
      }
      std::ranges::sort(values);
      if (std::ranges::adjacent_find(values) != values.end()) {
        return error(_("has two choices with the same value"));
      }
    }
    if (!IsValidSettingValue(setting, setting.mDefault)) {
      return error(
        setting.mType == Setting::Type::Choice
          ? _("has a default that isn't one of its choices")
          : _("has a default longer than 2,048 characters"));
    }
  }
  return std::nullopt;
}

std::vector<std::string> DropInvalidPluginSettings(Plugin::TabType& tab) {
  std::vector<std::string> errors;
  // One at a time, so that only the bad ones go
  for (auto& setting: std::exchange(tab.mSettings, {})) {
    tab.mSettings.push_back(std::move(setting));
    if (auto error = ValidatePluginSettings(tab)) {
      errors.push_back(std::move(*error));
      tab.mSettings.pop_back();
    }
  }
  return errors;
}

bool IsValidSettingValue(const Setting& setting, const nlohmann::json& value) {
  if (!value.is_string()) {
    return false;
  }
  const auto& text = value.get_ref<const std::string&>();
  switch (setting.mType) {
    case Setting::Type::Text: {
      const auto length = CountUTF8Characters(text);
      return length && *length <= MaxTextCharacters;
    }
    case Setting::Type::Choice:
      return std::ranges::contains(
        setting.mChoices, text, &Setting::Choice::mValue);
    case Setting::Type::Invalid:
      return false;
  }
  return false;
}

nlohmann::json ResolvePluginSettings(
  const Plugin::TabType& tab,
  const nlohmann::json& stored) {
  auto ret = nlohmann::json::object();
  for (const auto& setting: tab.mSettings) {
    const auto valid = stored.is_object() && stored.contains(setting.mID)
      && IsValidSettingValue(setting, stored.at(setting.mID));
    ret[setting.mID] =
      valid ? stored.at(setting.mID) : nlohmann::json(setting.mDefault);
  }
  return ret;
}

bool SetPluginSetting(
  const Plugin::TabType& tab,
  nlohmann::json& stored,
  std::string_view id,
  const nlohmann::json& value) {
  const auto setting = std::ranges::find(tab.mSettings, id, &Setting::mID);
  if (setting == tab.mSettings.end() || !IsValidSettingValue(*setting, value)) {
    return false;
  }

  auto next = stored.is_object() ? stored : nlohmann::json::object();
  if (value == setting->mDefault) {
    if (!next.erase(setting->mID)) {
      return false;
    }
    if (next.empty()) {
      next = nullptr;
    }
  } else {
    next[setting->mID] = value;
  }

  if (next == stored) {
    return false;
  }
  stored = std::move(next);
  return true;
}

}// namespace OpenKneeboard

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
#include <span>
#include <utility>

namespace OpenKneeboard {

namespace {

using Setting = Plugin::TabType::Setting;

constexpr std::size_t MaxSettings = 32;
constexpr std::size_t MaxTextCharacters = 2048;

std::string AppName(const Plugin::TabType& tab) {
  return PluginDisplayText(tab.mName.empty() ? tab.mID : tab.mName);
}

std::string TooMany(const std::string& app, std::size_t count) {
  return std::format(
    _("App `{}` has {} settings; the limit is {}"), app, count, MaxSettings);
}

/// `previous` are the ones it mustn't share an ID with; `position` is where it
/// is in the manifest, counting from 1.
std::optional<std::string> ValidateSetting(
  const std::string& app,
  const Setting& setting,
  std::span<const Setting> previous,
  std::size_t position) {
  // By position if there's no ID to name it with
  const auto name = setting.mID.empty() ? std::to_string(position)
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
  if (std::ranges::contains(previous, setting.mID, &Setting::mID)) {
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
  return std::nullopt;
}

}// namespace

std::optional<std::string> ValidatePluginSettings(const Plugin::TabType& tab) {
  const auto app = AppName(tab);
  if (tab.mSettings.size() > MaxSettings) {
    return TooMany(app, tab.mSettings.size());
  }

  const std::span settings {tab.mSettings};
  for (std::size_t i = 0; i < settings.size(); ++i) {
    if (
      auto error =
        ValidateSetting(app, settings[i], settings.first(i), i + 1)) {
      return error;
    }
  }
  return std::nullopt;
}

std::vector<std::string> DropInvalidPluginSettings(Plugin::TabType& tab) {
  const auto app = AppName(tab);
  const auto all = std::exchange(tab.mSettings, {});
  std::vector<std::string> errors;
  // One at a time, so that only the bad ones go
  for (std::size_t i = 0; i < all.size(); ++i) {
    auto error = ValidateSetting(app, all[i], tab.mSettings, i + 1);
    if (!error && tab.mSettings.size() == MaxSettings) {
      error = TooMany(app, all.size());
    }
    if (error) {
      errors.push_back(std::move(*error));
    } else {
      tab.mSettings.push_back(all[i]);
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

// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/Filesystem.hpp>
#include <OpenKneeboard/NewInstallation.hpp>
#include <OpenKneeboard/ProfileSettings.hpp>
#include <OpenKneeboard/Settings.hpp>
#include <OpenKneeboard/SettingsFile.hpp>

#include <OpenKneeboard/json/VRSettings.hpp>

#include <OpenKneeboard/dprint.hpp>
#include <OpenKneeboard/json.hpp>
#include <OpenKneeboard/utf8.hpp>

#include <shims/winrt/base.h>

#include <chrono>
#include <filesystem>
#include <format>
#include <stdexcept>

namespace OpenKneeboard {

template <class T>
[[nodiscard]]
static SettingsFileState MaybeSetFromJSON(
  T& out,
  const std::filesystem::path& path) {
  const auto fullPath =
    path.is_absolute() ? path : Filesystem::GetSettingsDirectory() / path;
  return LoadSettingsFile(fullPath, [&](const nlohmann::json& json) {
    if constexpr (std::same_as<T, nlohmann::json>) {
      // Only used for `mTabs`
      if (!(json.is_array() || json.is_null())) {
        throw std::invalid_argument("not a list");
      }
      out = json;
    } else {
      // Or a damaged file could be half applied
      auto value = out;
      OpenKneeboard::from_json(json, value);
      out = std::move(value);
    }
  });
}

/// Doesn't throw: a locked file mustn't end the app
static void RemoveSettingsFile(const std::filesystem::path& path) {
  std::error_code ec;
  std::filesystem::remove(path, ec);
  if (ec) {
    dprint.Warning("Couldn't remove '{}': {}", to_utf8(path), ec.message());
  }
}

template <class T>
static void MaybeSaveJSON(
  const T& parentValue,
  const T& value,
  const std::filesystem::path& path) {
  const auto fullPath =
    path.is_absolute() ? path : Filesystem::GetSettingsDirectory() / path;

  nlohmann::json j;
  // If a profile already modified a setting, keep that setting even if it
  // matches the parent now
  if (
    LoadSettingsFile(
      fullPath,
      [&j](const nlohmann::json& existing) {
        if (existing.is_object()) {
          j = existing;
        }
      })
    == SettingsFileState::Unreadable) {
    return;
  }

  to_json_with_default(j, parentValue, value);
  if (j.is_object() && j.size() > 0) {
    SaveSettingsFile(fullPath, j);
    return;
  }

  RemoveSettingsFile(fullPath);
}

/** Used for GamesList and TabsList, where we don't want to merge configs -
 * either inherit, or overwrite */
template <>
void MaybeSaveJSON<nlohmann::json>(
  const nlohmann::json& parentValue,
  const nlohmann::json& value,
  const std::filesystem::path& path) {
  const auto fullPath =
    path.is_absolute() ? path : Filesystem::GetSettingsDirectory() / path;

  if (value == parentValue) {
    // Does nothing if the profile already inherits it
    RemoveSettingsFile(fullPath);
    return;
  }

  SaveSettingsFile(fullPath, value);
}

/** Whole, as the lists only make sense with the apps they were made for: a
 * profile that follows its parent's apps follows its lists, too. */
static void SaveKneeboardApps(
  const Settings& parent,
  const Settings& settings,
  const bool isDefaultProfile,
  const std::filesystem::path& fullPath) {
  if (!ShouldSaveKneeboardApps(
        isDefaultProfile,
        settings.mKneeboardApps,
        parent.mKneeboardApps,
        settings.mTabs,
        parent.mTabs)) {
    RemoveSettingsFile(fullPath);
    return;
  }

  auto j = nlohmann::json::object();
  to_json(j, settings.mKneeboardApps);
  SaveSettingsFile(fullPath, j);
}

void Settings::Save(
  const winrt::guid defaultProfile,
  const winrt::guid activeProfile) const {
  const Settings previousSettings =
    Settings::Load(defaultProfile, activeProfile);

  if (previousSettings == *this) {
    return;
  }

  Settings parentSettings;
  if (activeProfile != defaultProfile) {
    parentSettings = Settings::Load(defaultProfile, defaultProfile);
  }

  const auto profileDir = std::filesystem::path {"Profiles"}
    / ProfileSettings::Profile::GetDirectoryName(activeProfile);

  const auto canSave = [&](const std::string& section) {
    if (
      mUnreadable.contains(section)
      || parentSettings.mUnreadable.contains(section)) {
      dprint.Warning("Not saving {}: its file couldn't be read", section);
      return false;
    }
    return true;
  };

  // Before the apps: a profile with its own apps but without this file would
  // lose its lists if saving was interrupted
  if (canSave("KneeboardApps")) {
    SaveKneeboardApps(
      parentSettings,
      *this,
      activeProfile == defaultProfile,
      Filesystem::GetSettingsDirectory() / profileDir / "KneeboardApps.json");
  }

#define IT(cpptype, x) \
  if constexpr (!std::same_as<cpptype, KneeboardAppsSettings>) { \
    if (canSave(#x)) { \
      MaybeSaveJSON(parentSettings.m##x, this->m##x, profileDir / #x ".json"); \
    } \
  }
  OPENKNEEBOARD_PER_PROFILE_SETTINGS_SECTIONS
#undef IT
#define IT(cpptype, x) \
  if (canSave(#x)) { \
    MaybeSaveJSON(parentSettings.m##x, this->m##x, #x ".json"); \
  }
  OPENKNEEBOARD_GLOBAL_SETTINGS_SECTIONS
#undef IT
}

template <>
void from_json_postprocess<Settings>(const nlohmann::json& j, Settings& s) {
  // Backwards-compatibility

  if (j.contains("DirectInputV2")) {
    s.mDirectInput = j.at("DirectInputV2");
  }
  if (j.contains("Doodle")) {
    s.mDoodles = j.at("Doodle");
  }
}

OPENKNEEBOARD_DEFINE_SPARSE_JSON(
  Settings,
  mTabs,
  mApp,
  mDirectInput,
  mDoodles,
  mText,
  mTabletInput,
  mViews,
  mVR)

#define RESET_IT(cpptype, name, path_suffix) \
  void Settings::Reset##name##Section( \
    const winrt::guid defaultProfile, const winrt::guid activeProfile) { \
    if (defaultProfile == activeProfile) { \
      m##name = {}; \
    } else { \
      m##name = Settings::Load(defaultProfile, defaultProfile).m##name; \
    } \
    RemoveSettingsFile(Filesystem::GetSettingsDirectory() / path_suffix); \
    mUnreadable.erase(#name); \
  }
#define IT(cpptype, name) \
  RESET_IT( \
    cpptype, \
    name, \
    "Profiles" / ProfileSettings::Profile::GetDirectoryName(activeProfile) \
      / #name ".json")
OPENKNEEBOARD_PER_PROFILE_SETTINGS_SECTIONS
#undef IT
#define IT(cpptype, name) RESET_IT(cpptype, name, #name ".json")
OPENKNEEBOARD_GLOBAL_SETTINGS_SECTIONS
#undef IT
#undef RESET_IT

// v1.2 -> v1.3
static void MigrateToProfiles(
  Settings& settings,
  const winrt::guid defaultProfile,
  const winrt::guid activeProfile) {
  if (defaultProfile != activeProfile) {
    return;
  }

  if (std::filesystem::exists(
        Filesystem::GetSettingsDirectory() / "Profiles")) {
    return;
  }

  auto legacySettingsFile =
    Filesystem::GetSettingsDirectory() / "Settings.json";
  if (!std::filesystem::exists(legacySettingsFile)) {
    return;
  }

  dprint("Migrating from legacy Settings.json");
  if (
    MaybeSetFromJSON(settings, legacySettingsFile)
    == SettingsFileState::Unreadable) {
    return;
  }
  std::filesystem::remove(legacySettingsFile);
  settings.Save(defaultProfile, defaultProfile);
}

// v1.7 introduced 'ViewsSettings'
static void MigrateToViewsSettings(Settings& settings) {
  const auto& oldVR = settings.mVR.mDeprecated;

  IndependentViewVRSettings vrConfig {
    .mPose = oldVR.mPrimaryLayer,
    .mMaximumPhysicalSize =
      {
        oldVR.mMaxWidth,
        oldVR.mMaxHeight,
      },
    .mEnableGazeZoom = oldVR.mEnableGazeZoom,
    .mZoomScale = oldVR.mZoomScale,
    .mGazeTargetScale = oldVR.mGazeTargetScale,
    .mOpacity = oldVR.mOpacity,
  };

  const ViewSettings primary {
    .mName = _("Kneeboard 1"),
    .mVR = ViewVRSettings::Independent(vrConfig),
  };

  if (settings.mApp.mDeprecated.mDualKneeboards.mEnabled) {
    const ViewSettings secondary {
      .mName = _("Kneeboard 2"),
      .mVR = ViewVRSettings::HorizontalMirrorOf(primary.mGuid),
    };
    settings.mViews.mViews = {primary, secondary};
  } else {
    settings.mViews.mViews = {primary};
  }
}

Settings Settings::Load(
  const winrt::guid defaultProfile,
  const winrt::guid activeProfile) try {
  dprint("Reading profile '{}' from disk", activeProfile);
  std::optional<Settings> parentSettings;
  Settings settings;

  if (
    activeProfile == defaultProfile
    && IsNewInstallation(Filesystem::GetSettingsDirectory())) {
    settings.mViews.mViews.clear();
  }

  MigrateToProfiles(settings, defaultProfile, activeProfile);

  if (activeProfile != defaultProfile) {
    dprint(
      "Recursing to profile {}'s parent profile {}",
      activeProfile,
      defaultProfile);
    settings = Settings::Load(defaultProfile, defaultProfile);
    parentSettings = settings;
  }

  const auto profileDir = Filesystem::GetSettingsDirectory() / "Profiles"
    / ProfileSettings::Profile::GetDirectoryName(activeProfile);

  bool haveTabs = true;
  const auto load = [&](
                      const std::string_view section,
                      auto& out,
                      const std::filesystem::path& path) {
    using enum SettingsFileState;
    const auto state = MaybeSetFromJSON(out, path);
    if (state == Unreadable) {
      settings.mUnreadable.emplace(section);
    }
    if (section == "Tabs" && (state == Unreadable || state == Damaged)) {
      haveTabs = false;
    }
    if (section == "Tabs" && state == Damaged) {
      // The next start drops the lost apps from the lists, which a repaired
      // file would need
      KeepSettingsFileCopy(profileDir / "KneeboardApps.json");
    }
  };

#define IT(cpptype, x) load(#x, settings.m##x, profileDir / #x ".json");
  OPENKNEEBOARD_PER_PROFILE_SETTINGS_SECTIONS
#undef IT
#define IT(cpptype, x) load(#x, settings.m##x, #x ".json");
  OPENKNEEBOARD_GLOBAL_SETTINGS_SECTIONS
#undef IT

  // The parent's lists must not show through: it could hide this profile's apps
  const auto kneeboardApps = profileDir / "KneeboardApps.json";
  if (
    parentSettings
    && !ShouldInheritKneeboardApps(
      std::filesystem::exists(kneeboardApps),
      settings.mTabs,
      parentSettings->mTabs)) {
    settings.mKneeboardApps = {};
    load("KneeboardApps", settings.mKneeboardApps, kneeboardApps);
  }
  if (settings.mUnreadable.contains("Tabs")) {
    // Its lists would be changed to fit the default apps
    settings.mUnreadable.insert("KneeboardApps");
  }
  if (haveTabs) {
    Kneeboards kneeboards {settings.mViews, settings.mKneeboardApps};
    DropDeletedApps(kneeboards, settings.mTabs);
    settings.mViews = std::move(kneeboards.mViews);
    settings.mKneeboardApps = std::move(kneeboards.mApps);
  }

  if (
    parentSettings
    && settings.mApp.mDeprecated.mDualKneeboards
      != parentSettings->mApp.mDeprecated.mDualKneeboards
    && (!std::filesystem::exists(profileDir / "Views.json"))) {
    MigrateToViewsSettings(settings);
  }

  // Split up and moved out of profiles in v1.9 (#547)
  const auto perProfileAppSettings = profileDir / "App.json";
  if (std::filesystem::exists(perProfileAppSettings)) {
    if (!std::filesystem::exists(profileDir / "UI.json")) {
      load("UI", settings.mUI, perProfileAppSettings);
    }
    if (
      MaybeSetFromJSON(settings.mApp, perProfileAppSettings)
      != SettingsFileState::Unreadable) {
      std::filesystem::remove(perProfileAppSettings);
    }
  }

  return settings;
} catch (const std::filesystem::filesystem_error& e) {
  dprint.Warning(
    "Filesystem error when reading settings: {:#010x} {}",
    std::bit_cast<uint32_t>(e.code().value()),
    e.what());
  const auto message = std::format(
    _("There was a filesystem error when trying to load your settings: "
      "{:#010x} {}"),
    std::bit_cast<uint32_t>(e.code().value()),
    e.what());
  const auto wideMessage = winrt::to_hstring(message);
  MessageBoxW(
    nullptr,
    wideMessage.c_str(),
    L"OpenKneeboard",
    MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
  return Settings {};
}

}// namespace OpenKneeboard

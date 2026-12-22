// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.

// clang-format off
#include "pch.h"
#include "InstallPlugin.h"
// clang-format on

#include "FilePicker.h"
#include "Globals.h"
#include "PluginActions.h"

#include <OpenKneeboard/AppSettings.hpp>
#include <OpenKneeboard/Elevation.hpp>
#include <OpenKneeboard/Filesystem.hpp>
#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/KneeboardText.hpp>
#include <OpenKneeboard/LaunchURI.hpp>
#include <OpenKneeboard/Plugin.hpp>
#include <OpenKneeboard/PluginApproval.hpp>
#include <OpenKneeboard/PluginComponentValidate.hpp>
#include <OpenKneeboard/PluginInstallText.hpp>
#include <OpenKneeboard/PluginRuntime.hpp>
#include <OpenKneeboard/PluginSettings.hpp>
#include <OpenKneeboard/PluginStore.hpp>
#include <OpenKneeboard/PluginTab.hpp>
#include <OpenKneeboard/TabsList.hpp>

#include <OpenKneeboard/dprint.hpp>
#include <OpenKneeboard/format/filesystem.hpp>
#include <OpenKneeboard/semver.hpp>
#include <OpenKneeboard/utf8.hpp>
#include <OpenKneeboard/version.hpp>

#include <shims/winrt/base.h>

#include <shellapi.h>

#include <winrt/Microsoft.UI.Xaml.Controls.h>

#include <wil/resource.h>

#include <felly/unique_any.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <expected>
#include <filesystem>
#include <fstream>
#include <ranges>
#include <unordered_set>

#include <processenv.h>
#include <zip.h>

using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt;

namespace {

enum class PluginInstallAction {
  Install,
  Update,
  NothingToDo,// Already up to date.
};

struct unique_zip_error_traits {
  using value_type = zip_error_t;
  using storage_type = std::optional<zip_error_t>;

  static constexpr auto default_value() { return std::nullopt; }

  static constexpr bool has_value(const storage_type& s) {
    return s.has_value();
  }
  static constexpr bool has_value(const value_type&) { return true; }

  template <class S>
  static constexpr decltype(auto) value(S&& storage) {
    return std::forward<S>(storage).value();
  }

  static void destroy(storage_type& s) {
    zip_error_fini(&s.value());
    s.reset();
  }

  static void construct(storage_type& s) {
    s.emplace();
    zip_error_init(&s.value());
  }

  static void construct(storage_type& s, const int error_code) {
    s.emplace();
    zip_error_init_with_code(&s.value(), error_code);
  }

  static void construct(storage_type& s, value_type&& v) {
    s.emplace(std::move(v));
  }
};

using unique_zip_ptr = felly::unique_any<zip_t*, &zip_close>;
using unique_zip_error = felly::basic_unique_any<unique_zip_error_traits>;
using unique_zip_file = felly::unique_any<zip_file_t*, &zip_fclose>;
}// namespace

namespace OpenKneeboard {
static task<void> ShowPluginInstallationError(
  XamlRoot xamlRoot,
  std::filesystem::path path,
  std::string_view error) {
  dprint.Error("Plugin installation error for `{}`: {}", path, error);

  StackPanel layout;
  layout.Margin({8, 8, 8, 8});
  layout.Spacing(12);
  {
    TextBlock p;
    p.Text(std::format(_(L"Couldn't install `{}`:"), path.filename()));
    p.TextWrapping(TextWrapping::WrapWholeWords);
    layout.Children().Append(p);
  }
  {
    TextBlock p;
    p.Text(winrt::to_hstring(error));
    p.TextWrapping(TextWrapping::WrapWholeWords);
    layout.Children().Append(p);
  }

  ContentDialog dialog;
  dialog.XamlRoot(xamlRoot);
  dialog.Title(winrt::box_value(to_hstring(_(L"Install Plugin"))));
  dialog.Content(layout);
  dialog.CloseButtonText(_(L"OK"));
  dialog.DefaultButton(ContentDialogButton::Close);

  co_await dialog.ShowAsync();

  co_return;
}

template <class... Args>
  requires(sizeof...(Args) >= 1)
static task<void> ShowPluginInstallationError(
  XamlRoot xamlRoot,
  std::filesystem::path path,
  std::format_string<Args...> errorFmt,
  Args&&... args) {
  return ShowPluginInstallationError(
    xamlRoot, path, std::format(errorFmt, std::forward<Args>(args)...));
}

static task<bool> FieldIsNonEmpty(
  XamlRoot xamlRoot,
  const auto path,
  const auto fieldName,
  auto value) {
  if (value == decltype(value) {}) {
    co_await ShowPluginInstallationError(
      xamlRoot,
      path,
      std::format(
        _("Field `{}` is required, and must not non-empty."), fieldName));
    co_return false;
  }
  co_return true;
}

/// Reads a whole zip entry; entries over 64 MiB are an error.
static std::expected<std::vector<uint8_t>, std::string> ReadZipEntry(
  zip_t* zip,
  const std::vector<std::string>& entryNames,
  const std::string& name) {
  constexpr zip_uint64_t maxSize = 64 * 1024 * 1024;
  // Same normalization as the collision check, so this is the entry that
  // lands on disk.
  const auto found = FindPluginZipEntry(entryNames, name);
  if (!found) {
    return std::unexpected {
      std::format(_("Plugin does not contain the component `{}`"), name)};
  }
  const auto index = static_cast<zip_int64_t>(*found);
  zip_stat_t stat;
  zip_stat_init(&stat);
  if (
    zip_stat_index(zip, index, 0, &stat) != 0
    || (stat.valid & ZIP_STAT_SIZE) == 0) {
    return std::unexpected {
      std::format(_("Component `{}` has an unknown size"), name)};
  }
  if (stat.size > maxSize) {
    return std::unexpected {std::format(
      _("Component `{}` is larger than the maximum of 64MiB"), name)};
  }
  unique_zip_file file {zip_fopen_index(zip, index, 0)};
  if (!file) {
    return std::unexpected {
      std::format(_("Failed to open component `{}`"), name)};
  }
  std::vector<uint8_t> bytes(stat.size);
  const auto read = zip_fread(file.get(), bytes.data(), bytes.size());
  if (read < 0 || static_cast<zip_uint64_t>(read) != stat.size) {
    return std::unexpected {
      std::format(_("Failed to read component `{}`"), name)};
  }
  return bytes;
}

/// Returns an error message on failure.
static std::optional<std::string> ExtractZip(
  zip_t* zip,
  const std::filesystem::path& extractRoot) {
  const auto root = extractRoot.lexically_normal();
  const auto entryCount = zip_get_num_entries(zip, 0);
  zip_stat_t stat {};
  for (zip_int64_t i = 0; i < entryCount; ++i) {
    zip_stat_init(&stat);
    zip_stat_index(zip, i, 0, &stat);
    constexpr auto requiredValid = ZIP_STAT_NAME | ZIP_STAT_SIZE;
    if ((stat.valid & requiredValid) != requiredValid) {
      return std::format(
        _("Entry {} in the plugin does not have required metadata"), i);
    }

    const std::string_view name {stat.name};
    unique_zip_file zipFile(zip_fopen_index(zip, i, 0));
    if (!zipFile) {
      return std::format(_("Failed to open `{}` in the plugin"), name);
    }
    const auto outPath = (extractRoot / stat.name).lexically_normal();
    // Defense in depth; entry names were already checked.
    const auto relative = outPath.lexically_relative(root);
    if (
      relative.empty() || *relative.begin() == ".." || relative.is_absolute()) {
      return std::format(_("Entry `{}` is outside the plugin directory"), name);
    }
    std::error_code ec;
    if (name.ends_with('/') || name.ends_with('\\')) {
      std::filesystem::create_directories(outPath, ec);
      if (ec) {
        return std::format(
          _("Failed to create directory `{}`: {}"), name, ec.message());
      }
      continue;
    }
    std::filesystem::create_directories(outPath.parent_path(), ec);
    if (ec) {
      return std::format(
        _("Failed to create directory for `{}`: {}"), name, ec.message());
    }

    // Create-new only: if any name aliases an existing file in a way the
    // name check missed, fail rather than overwrite.
    std::ofstream f(outPath, std::ios::binary | std::ios::noreplace);
    if (!f) {
      return std::format(_("Failed to create `{}`"), name);
    }

    constexpr std::size_t chunkSize = 4 * 1024;// 4KB
    char buffer[chunkSize];

    decltype(stat.size) bytesRead = 0;
    while (bytesRead < stat.size) {
      const auto bytesReadThisChunk =
        zip_fread(zipFile.get(), buffer, std::size(buffer));
      if (bytesReadThisChunk <= 0) {
        const auto zipError = zip_file_get_error(zipFile.get());
        return std::format(
          _("Failed to read `{}` from the plugin: {} ({})"),
          name,
          zip_error_strerror(zipError),
          zip_error_code_zip(zipError));
      }
      f.write(buffer, bytesReadThisChunk);
      if (!f) {
        return std::format(_("Failed to write `{}`"), name);
      }
      bytesRead += bytesReadThisChunk;
    }
    f.close();
    if (f.fail()) {
      return std::format(_("Failed to write `{}`"), name);
    }
  }
  return std::nullopt;
}

static PluginInstallAction GetPluginInstallAction(
  KneeboardState* kneeboard,
  const Plugin& plugin) {
  const auto installedPlugins = kneeboard->GetPluginStore()->GetPlugins();
  const auto it = std::ranges::find(installedPlugins, plugin.mID, &Plugin::mID);
  if (it == installedPlugins.end()) {
    return PluginInstallAction::Install;
  }

  if (
    it->mMetadata.mPluginSemanticVersion
    == plugin.mMetadata.mPluginSemanticVersion) {
    return PluginInstallAction::NothingToDo;
  }

  return PluginInstallAction::Update;
}

static std::string PermissionDialogText(
  const std::string& header,
  const Plugin::Permissions& permissions) {
  if (PermissionLines(permissions).empty()) {
    return "\n\n" + DescribePermissions(permissions);
  }
  return std::format("\n\n{}\n{}", header, DescribePermissions(permissions));
}

static task<void> InstallPlugin(
  audited_weak_ptr<KneeboardState> weakKneeboard,
  XamlRoot xamlRoot,
  std::filesystem::path path,
  Plugin plugin,
  zip_t* zip,
  const std::vector<std::string>& entryNames,
  const char* metadataName) {
  if (!co_await FieldIsNonEmpty(xamlRoot, path, "ID", plugin.mID)) {
    co_return;
  }

#define CHECK(FIELD) \
  if (!co_await FieldIsNonEmpty( \
        xamlRoot, path, #FIELD, plugin.mMetadata.m##FIELD)) { \
    co_return; \
  }
  CHECK(PluginName)
  CHECK(PluginReadableVersion)
  CHECK(PluginSemanticVersion)
  CHECK(OKBMinimumVersion)
#undef CHECK
  // Plugin-supplied text, made safe to show in dialogs
  const auto displayName = PluginDisplayText(plugin.mMetadata.mPluginName);
  const auto displayVersion =
    PluginDisplayText(plugin.mMetadata.mPluginReadableVersion);
  const auto displayAuthor = PluginDisplayText(plugin.mMetadata.mAuthor);
  if (plugin.mTabTypes.empty()) {
    co_await ShowPluginInstallationError(
      xamlRoot, path, "It contains no tab types, so does nothing");
    co_return;
  }

  const auto pluginIdPrefix = plugin.mID + ";";
  for (const auto& tab: plugin.mTabTypes) {
    if (!tab.mID.starts_with(pluginIdPrefix)) {
      co_await ShowPluginInstallationError(
        xamlRoot,
        path,
        "TabType ID `{}` must start with `{}` and doesn't",
        tab.mID,
        pluginIdPrefix);
      co_return;
    }
    const auto tabIdPrefix = tab.mID + ";";
    for (const auto& action: tab.mCustomActions) {
      if (!action.mID.starts_with(tabIdPrefix)) {
        co_await ShowPluginInstallationError(
          xamlRoot,
          path,
          "Custom action ID `{}` must start with `{}` and doesn't",
          action.mID,
          tabIdPrefix);
        co_return;
      }
    }
    if (const auto error = ValidatePluginSettings(tab)) {
      co_await ShowPluginInstallationError(xamlRoot, path, *error);
      co_return;
    }
  }

  if (
    CompareVersions(plugin.mMetadata.mOKBMinimumVersion, Version::ReleaseName)
    == ThreeWayCompareResult::GreaterThan) {
    co_await ShowPluginInstallationError(
      xamlRoot, path, "This plugin requires a newer version of OpenKneeboard.");
    co_return;
  }

  auto kneeboard = weakKneeboard.lock();
  if (!kneeboard) {
    dprint.Error("plugin store has gone away");
    OPENKNEEBOARD_BREAK;
    co_return;
  }

  // For component plugins: what is newly asked for, vs what is already approved
  Plugin::Permissions newPermissions;
  if (plugin.HasComponent()) {
    const auto componentPath =
      NormalizePluginComponentPath(plugin.mComponent->mPath);
    if (!componentPath) {
      co_await ShowPluginInstallationError(
        xamlRoot,
        path,
        _("Component path `{}` is not a relative path inside the plugin"),
        plugin.mComponent->mPath);
      co_return;
    }
    // Reading and validating (a full compile of up to 64 MiB) can take a
    // while: do it off the UI thread. Nothing below touches UI objects until
    // we're back.
    std::string validationError;
    {
      winrt::apartment_context uiThread;
      co_await winrt::resume_background();
      const auto wasm = ReadZipEntry(zip, entryNames, *componentPath);
      validationError = wasm
        ? ValidatePluginComponent(*wasm, plugin.mPermissions)
        : wasm.error();
      co_await uiThread;
    }
    if (!validationError.empty()) {
      co_await ShowPluginInstallationError(xamlRoot, path, validationError);
      co_return;
    }

    const auto& approvals = kneeboard->GetAppSettings().mPluginApprovals;
    const auto approved = approvals.find(plugin.mID);
    newPermissions = NewPermissions(
      plugin.mPermissions,
      approved == approvals.end() ? Plugin::Permissions {} : approved->second);
  }

  const auto action = GetPluginInstallAction(kneeboard.get(), plugin);
  switch (action) {
    case PluginInstallAction::NothingToDo: {
      ContentDialog dialog;
      dialog.XamlRoot(xamlRoot);
      dialog.Title(
        winrt::box_value(to_hstring(_(L"Plugin Already Installed"))));
      dialog.Content(
        winrt::box_value(to_hstring(
          std::format(
            _("Plugin '{}' v{} is already installed."),
            displayName,
            displayVersion))));
      dialog.PrimaryButtonText(_(L"Tab Settings"));
      dialog.CloseButtonText(_(L"OK"));
      dialog.DefaultButton(ContentDialogButton::Close);

      if (co_await dialog.ShowAsync() == ContentDialogResult::Primary) {
        co_await LaunchURI(
          std::format(
            "{}:///{}", SpecialURIs::Scheme, SpecialURIs::Paths::SettingsTabs));
      }
      co_return;
    }
    case PluginInstallAction::Install: {
      ContentDialog dialog;
      dialog.XamlRoot(xamlRoot);
      dialog.Title(winrt::box_value(to_hstring(_(L"Install Plugin?"))));
      auto text =
        std::format(_("Do you want to install the plugin '{}'?"), displayName);
      if (plugin.HasComponent()) {
        if (!displayAuthor.empty()) {
          text = std::format(
            _("Do you want to install the plugin '{}' by {}?"),
            displayName,
            displayAuthor);
        }
        text += PermissionDialogText(
          _("This plugin will be able to:"), plugin.mPermissions);
      }
      dialog.Content(winrt::box_value(to_hstring(text)));
      dialog.PrimaryButtonText(_(L"Install"));
      dialog.CloseButtonText(_(L"Cancel"));
      dialog.DefaultButton(ContentDialogButton::Close);

      if (co_await dialog.ShowAsync() != ContentDialogResult::Primary) {
        co_return;
      }
      break;
    }

    case PluginInstallAction::Update: {
      ContentDialog dialog;
      dialog.XamlRoot(xamlRoot);
      dialog.Title(winrt::box_value(to_hstring(_(L"Update Plugin?"))));
      auto text = std::format(
        _("Do you want to update the plugin '{}' to version {}? Any tabs "
          "from "
          "this plugin will be reloaded."),
        displayName,
        displayVersion);
      if (plugin.HasComponent() && !PermissionLines(newPermissions).empty()) {
        text +=
          PermissionDialogText(_("This update also asks to:"), newPermissions);
      }
      dialog.Content(winrt::box_value(to_hstring(text)));
      dialog.PrimaryButtonText(_(L"Update"));
      dialog.CloseButtonText(_(L"Cancel"));
      dialog.DefaultButton(ContentDialogButton::Primary);

      if (co_await dialog.ShowAsync() != ContentDialogResult::Primary) {
        co_return;
      }
      break;
    }
  }

  const auto extractRoot =
    Filesystem::GetInstalledPluginsDirectory() / plugin.GetIDHash();
  bool removedPrevious = false;
  // False if we couldn't tell whether a previous installation exists: then
  // the directory may be a working install, so the error path must keep it.
  bool mayRemoveRoot = true;
  std::optional<std::string> extractError;
  {
    std::error_code ec;
    const auto exists = std::filesystem::exists(extractRoot, ec);
    if (ec) {
      mayRemoveRoot = false;
      extractError = std::format(
        _("Failed to check for a previous installation: {}"), ec.message());
    } else {
      removedPrevious = exists;
    }
  }
  if (removedPrevious) {
    dprint.Warning(
      "Removing previous plugin installation from {}", extractRoot);
    removedPrevious = true;
  }
  dprint("Extracting `{}` to {}`", path, extractRoot);

  if (!extractError) {
    std::error_code ec;
    if (removedPrevious) {
      std::filesystem::remove_all(extractRoot, ec);
      if (ec) {
        extractError = std::format(
          _("Failed to remove the previous installation: {}"), ec.message());
      }
    }
    if (!extractError) {
      std::filesystem::create_directories(extractRoot, ec);
      if (ec) {
        extractError = std::format(
          _("Failed to create the plugin directory: {}"), ec.message());
      }
    }
  }
  if (!extractError) {
    extractError = ExtractZip(zip, extractRoot);
  }
  if (
    !extractError && !plugin.HasComponent()
    && std::string_view {metadataName} != "v2.json") {
    // Loose names: if any alias made a `v2.json` (alternate stream, 8.3 name,
    // Unicode case...), PluginStore would load it, unapproved. Windows
    // resolves every alias, so ask it.
    std::error_code ec;
    if (std::filesystem::exists(extractRoot / "v2.json", ec) || ec) {
      extractError = _("The plugin contains an unexpected `v2.json`");
    }
  }

  if (const auto error = extractError) {
    if (mayRemoveRoot) {
      std::error_code ignored;
      std::filesystem::remove_all(extractRoot, ignored);
    }
    if (removedPrevious) {
      // The approved installation is gone; don't leave its approval behind.
      auto settings = kneeboard->GetAppSettings();
      if (settings.mPluginApprovals.erase(plugin.mID)) {
        co_await kneeboard->SetAppSettings(settings);
      }
    }
    co_await ShowPluginInstallationError(xamlRoot, path, *error);
    co_return;
  }

  {
    auto settings = kneeboard->GetAppSettings();
    if (plugin.HasComponent()) {
      // Replace, not merge: an update that drops a permission narrows it.
      settings.mPluginApprovals[plugin.mID] = plugin.mPermissions;
      co_await kneeboard->SetAppSettings(settings);
    } else if (settings.mPluginApprovals.erase(plugin.mID)) {
      // Updated to a plugin without a component: the approval is stale.
      co_await kneeboard->SetAppSettings(settings);
    }
  }

  // Replaces an updated plugin by ID, so a back end started from here on, and
  // the reloaded tabs, use the new manifest.
  plugin.mJSONPath = extractRoot / metadataName;
  auto store = kneeboard->GetPluginStore();
  if (!store) {
    dprint.Error("plugin store has gone away");
    OPENKNEEBOARD_BREAK;
    co_return;
  }
  store->Append(plugin);

  // Reload its tabs on any install, so tabs left behind by an uninstall work
  // again.
  {
    const auto pluginTabIDs =
      std::views::transform(plugin.mTabTypes, &Plugin::TabType::mID)
      | std::ranges::to<std::unordered_set>();
    auto reloads = kneeboard->GetTabsList()->GetTabs()
      | std::views::transform([](auto tab) {
                     return std::dynamic_pointer_cast<PluginTab>(tab);
                   })
      | std::views::filter([pluginTabIDs](auto tab) {
                     if (!tab) {
                       return false;
                     }
                     return pluginTabIDs.contains(tab->GetPluginTabTypeID());
                   })
      | std::views::transform(&ITab::Reload) | std::ranges::to<std::vector>();
    for (auto&& reload: reloads) {
      co_await std::move(reload);
    }
  }

  if (action == PluginInstallAction::Update) {
    ContentDialog dialog;
    dialog.XamlRoot(xamlRoot);
    dialog.Title(winrt::box_value(to_hstring(_(L"Plugin Updated"))));
    dialog.Content(
      winrt::box_value(to_hstring(
        std::format(
          _("'{}' has been updated to v{}"), displayName, displayVersion))));
    dialog.PrimaryButtonText(_(L"Tab Settings"));
    dialog.CloseButtonText(_(L"OK"));
    dialog.DefaultButton(ContentDialogButton::Close);

    if (co_await dialog.ShowAsync() == ContentDialogResult::Primary) {
      co_await LaunchURI(
        std::format(
          "{}:///{}", SpecialURIs::Scheme, SpecialURIs::Paths::SettingsTabs));
    }
    co_return;
  }
  OPENKNEEBOARD_ASSERT(action == PluginInstallAction::Install);

  if (
    const auto removed = GetRemovedPluginApps(
      kneeboard->GetKneeboards().mApps,
      plugin.mTabTypes | std::views::transform(&Plugin::TabType::mID)
        | std::ranges::to<std::vector>());
    !removed.empty()) {
    const auto names = removed | std::views::transform(&GetSavedAppTitle)
      | std::ranges::to<std::vector>();
    TextBlock text;
    text.TextWrapping(TextWrapping::Wrap);
    text.Text(to_hstring(RestorePluginAppsText(displayName, names)));
    ContentDialog dialog;
    dialog.XamlRoot(xamlRoot);
    dialog.Title(winrt::box_value(to_hstring(_(L"Plugin Installed"))));
    dialog.Content(text);
    dialog.PrimaryButtonText(
      to_hstring(std::format(_("Restore {}"), JoinNames(names))));
    dialog.CloseButtonText(_(L"Close"));
    dialog.DefaultButton(ContentDialogButton::Primary);
    const auto profile = kneeboard->GetProfileSettings().mActiveProfile;
    if (co_await dialog.ShowAsync() != ContentDialogResult::Primary) {
      co_return;
    }
    const auto isSameProfile = [&]() {
      return kneeboard->GetProfileSettings().mActiveProfile == profile;
    };
    // A bound button can switch profile while the dialog is open. A copied
    // profile has the same removed apps.
    if (!isSameProfile()) {
      co_await ShowSomethingChanged(xamlRoot, _("Nothing was restored"));
      co_return;
    }
    const auto restored = co_await RestoreApps(
      xamlRoot,
      kneeboard,
      removed | std::views::transform(&GetSavedAppID)
        | std::ranges::to<std::vector>());
    if (isSameProfile()) {
      co_await OfferToAssignPluginApps(kneeboard, restored);
    }
    co_return;
  }

  {
    ContentDialog dialog;
    dialog.XamlRoot(xamlRoot);
    dialog.Title(winrt::box_value(to_hstring(_(L"Plugin Installed"))));

    StackPanel layout;
    dialog.Content(layout);

    layout.Spacing(8);
    layout.Orientation(Orientation::Vertical);

    TextBlock caption;
    layout.Children().Append(caption);
    caption.Text(to_hstring(
      std::format(
        _("The plugin '{}' is now installed; would you like to add tabs from "
          "this plugin?"),
        displayName)));
    caption.TextWrapping(TextWrapping::WrapWholeWords);

    auto tabsToAppend = plugin.mTabTypes
      | std::views::transform(&Plugin::TabType::mID)
      | std::ranges::to<std::vector>();

    for (const auto& tabType: plugin.mTabTypes) {
      CheckBox checkBox;
      layout.Children().Append(checkBox);

      checkBox.IsChecked(true);
      checkBox.Content(
        box_value(to_hstring(std::format(_("Add a '{}' tab"), tabType.mName))));
      checkBox.Checked([&tabsToAppend, id = tabType.mID, dialog](auto&&...) {
        tabsToAppend.push_back(id);
        dialog.IsPrimaryButtonEnabled(!tabsToAppend.empty());
      });
      checkBox.Unchecked([&tabsToAppend, id = tabType.mID, dialog](auto&&...) {
        auto it = std::ranges::find(tabsToAppend, id);
        if (it != tabsToAppend.end()) {
          tabsToAppend.erase(it);
          dialog.IsPrimaryButtonEnabled(!tabsToAppend.empty());
        }
      });
    }

    dialog.PrimaryButtonText(_(L"Add tabs"));
    dialog.CloseButtonText(_(L"Close"));
    dialog.DefaultButton(ContentDialogButton::Primary);

    const auto profile = kneeboard->GetProfileSettings().mActiveProfile;
    const auto result = co_await dialog.ShowAsync();
    if (result != ContentDialogResult::Primary) {
      co_return;
    }

    std::vector<std::shared_ptr<ITab>> added;
    for (const auto& id: tabsToAppend) {
      added.push_back(
        co_await PluginTab::Create(
          kneeboard->GetDXResources(),
          kneeboard.get(),
          {},
          std::ranges::find(plugin.mTabTypes, id, &Plugin::TabType::mID)->mName,
          {.mPluginTabTypeID = id}));
    }
    // A bound button can switch profile while the dialog is open
    if (kneeboard->GetProfileSettings().mActiveProfile != profile) {
      co_await ShowSomethingChanged(xamlRoot, _("Nothing was added"));
      co_return;
    }
    auto tabsStore = kneeboard->GetTabsList();
    auto tabs = tabsStore->GetTabs();
    tabs.append_range(added);
    co_await tabsStore->SetTabs(tabs);
    co_await OfferToAssignPluginApps(
      kneeboard,
      added | std::views::transform(&ITab::GetPersistentID)
        | std::ranges::to<std::vector>());
  }
}

task<void> PickAndInstallPlugin(
  audited_weak_ptr<KneeboardState> kneeboard,
  XamlRoot xamlRoot) {
  constexpr winrt::guid thisCall {
    0x6f2c1a4e,
    0x0d3b,
    0x4c8e,
    {0x9a, 0x51, 0x2e, 0x7f, 0x43, 0xb8, 0x16, 0xd2}};
  FilePicker picker(gMainWindow);
  picker.SettingsIdentifier(thisCall);
  picker.SuggestedStartLocation(FOLDERID_Downloads);
  picker.AppendFileType(_(L"OpenKneeboard plugin"), {L".OpenKneeboardPlugin"});
  const auto path = picker.PickSingleFile();
  if (!path) {
    co_return;
  }
  co_await InstallPluginFromPath(kneeboard, xamlRoot, *path);
}

task<void> InstallPluginFromPath(
  audited_weak_ptr<KneeboardState> kneeboard,
  XamlRoot xamlRoot,
  std::filesystem::path path) {
  dprint("Attempting to install plugin `{}`", path);
  if (!std::filesystem::exists(path)) {
    dprint.Error("asked to install plugin `{}`, which does not exist", path);
    co_return;
  }
  if (!std::filesystem::is_regular_file(path)) {
    dprint.Error(
      "asked to install plugin `{}`, which is not a regular file", path);
    co_return;
  }

  if (IsElevated() || IsShellElevated()) {
    co_await ShowPluginInstallationError(
      xamlRoot,
      path,
      _("Plugins can not be installed while OpenKneeboard is running as "
        "administrator."));
    co_return;
  }

  int zipErrorCode {};
  unique_zip_ptr zip {
    zip_open(path.string().c_str(), ZIP_RDONLY, &zipErrorCode)};
  if (zipErrorCode) {
    unique_zip_error zerror {std::in_place, zipErrorCode};
    co_await ShowPluginInstallationError(
      xamlRoot,
      path,
      _("Failed to open the file: \"{}\" ({}) "),
      zip_error_strerror(&zerror),
      zipErrorCode);
    co_return;
  }

  std::vector<std::string> names;
  {
    const auto entryCount = zip_get_num_entries(zip.get(), 0);
    for (zip_int64_t i = 0; i < entryCount; ++i) {
      const auto name = zip_get_name(zip.get(), i, 0);
      names.emplace_back(name ? name : "");
    }
    if (
      const auto error =
        ValidatePluginZipEntryNames(names, PluginZipNameMode::Loose)) {
      co_await ShowPluginInstallationError(xamlRoot, path, *error);
      co_return;
    }
  }

  const char* metadataName = "v2.json";
  auto metadataEntry = FindPluginZipManifest(names, metadataName);
  if (metadataEntry && !*metadataEntry) {
    metadataName = "v1.json";
    metadataEntry = FindPluginZipManifest(names, metadataName);
  }
  if (!metadataEntry) {
    co_await ShowPluginInstallationError(xamlRoot, path, metadataEntry.error());
    co_return;
  }
  if (!*metadataEntry) {
    co_await ShowPluginInstallationError(
      xamlRoot,
      path,
      _("Plugin does not contain required metadata `v1.json` or `v2.json`"));
    co_return;
  }

  const auto metadataFileIndex = static_cast<zip_int64_t>(**metadataEntry);
  zip_stat_t zstat;
  zip_stat_init(&zstat);
  zip_stat_index(zip.get(), metadataFileIndex, 0, &zstat);

  if ((zstat.valid & ZIP_STAT_SIZE) == 0) {
    co_await ShowPluginInstallationError(
      xamlRoot,
      path,
      _("Metadata file `{}` has an unknown size"),
      metadataName);
    co_return;
  }
  if (zstat.size > (1024 * 1024)) {
    co_await ShowPluginInstallationError(
      xamlRoot,
      path,
      _("Metadata file `{}` has an uncompressed size of {} bytes, which "
        "is larger than the maximum of 1MB"),
      metadataName,
      zstat.size);
    co_return;
  }

  unique_zip_file metadataFile {
    zip_fopen_index(zip.get(), metadataFileIndex, 0)};

  if (!metadataFile) {
    const auto error = zip_get_error(zip.get());
    co_await ShowPluginInstallationError(
      xamlRoot,
      path,
      std::format(
        _("Failed to open metadata file within plugin: \"{}\" ({})"),
        zip_error_strerror(error),
        zip_error_code_zip(error)));
    co_return;
  }

  std::string buf;
  buf.resize(zstat.size, '\0');
  // Okie, this is nasty, but need C pointers...
  const auto bufBegin = buf.data();
  const auto bufEnd = bufBegin + buf.size();

  for (auto it = buf.data(); it < bufEnd;) {
    const auto bytesRead = zip_fread(metadataFile.get(), it, bufEnd - it);
    if (bytesRead == 0) {
      if (it != bufEnd) {
        co_await ShowPluginInstallationError(
          xamlRoot,
          path,
          std::format(
            _("Read {} bytes from plugin metadata file, expected {} bytes"),
            buf.size(),
            zstat.size));
        co_return;
      }
      break;
    }
    if (bytesRead > 0) {
      it += bytesRead;
      continue;
    }
    // bytesRead < 0, error
    const auto error = zip_get_error(zip.get());
    co_await ShowPluginInstallationError(
      xamlRoot,
      path,
      std::format(
        _("Reading metadata file within plugin failed after {} bytes: \"{}\" "
          "({})"),
        bytesRead,
        zip_error_strerror(error),
        zip_error_code_zip(error)));
    co_return;
  }

  // We can't `co_await` to show a dialog in a catch block, so keep it until
  // later
  std::expected<Plugin, std::string> parseResult;
  try {
    const auto j = nlohmann::json::parse(buf);
    parseResult = j.get<Plugin>();

    const nlohmann::json roundTripJSON = *parseResult;
    const auto roundTripPlugin = roundTripJSON.get<Plugin>();
    if (roundTripPlugin != *parseResult) {
      dprint(
        "Plugin JSON round-trip mismatch\nOriginal JSON: {}\nRound-trip "
        "JSON: "
        "{}",
        j.dump(2),
        roundTripJSON.dump(2));
      OPENKNEEBOARD_BREAK;
      parseResult = std::unexpected {"JSON <=> Plugin had lossy round-trip."};
    }
  } catch (const nlohmann::json::exception& e) {
    parseResult = std::unexpected {
      std::format("Couldn't parse metadata file: {} ({})", e.what(), e.id)};
  }
  if (parseResult.has_value() && parseResult->HasComponent()) {
    // Plugins with code get the strict name rules, before any disk change.
    if (const auto error = ValidatePluginZipEntryNames(names)) {
      co_await ShowPluginInstallationError(xamlRoot, path, *error);
      co_return;
    }
  }
  if (parseResult.has_value()) {
    co_await InstallPlugin(
      kneeboard, xamlRoot, path, *parseResult, zip.get(), names, metadataName);
  } else {
    co_await ShowPluginInstallationError(xamlRoot, path, parseResult.error());
    co_return;
  }
}

task<void> InstallPlugin(
  audited_weak_ptr<KneeboardState> kneeboard,
  XamlRoot xamlRoot,
  const wchar_t* const commandLine) {
  int argc {};
  const wil::unique_hlocal_ptr<PWSTR[]> argv {
    CommandLineToArgvW(commandLine, &argc)};

  for (int i = 0; i < argc; ++i) {
    const std::wstring_view arg {argv[i]};
    if (arg != L"--plugin") {
      continue;
    }
    if (i == argc - 1) {
      dprint.Error("`--plugin` passed, but no plugin specified.");
      OPENKNEEBOARD_BREAK;
      co_return;
    }
    co_await InstallPluginFromPath(kneeboard, xamlRoot, argv[i + 1]);
    co_return;
  }

  co_return;
}

task<bool> ApprovePluginPermissions(
  XamlRoot xamlRoot,
  KneeboardState* kneeboard,
  const Plugin& plugin) {
  ContentDialog dialog;
  dialog.XamlRoot(xamlRoot);
  dialog.Title(winrt::box_value(to_hstring(_(L"Approve Plugin?"))));
  dialog.Content(
    winrt::box_value(to_hstring(
      std::format(
        _("Do you want to allow the plugin '{}' to run?"),
        PluginDisplayText(plugin.mMetadata.mPluginName))
      + PermissionDialogText(
        _("This plugin will be able to:"), plugin.mPermissions))));
  dialog.PrimaryButtonText(_(L"Approve"));
  dialog.CloseButtonText(_(L"Cancel"));
  dialog.DefaultButton(ContentDialogButton::Close);

  if (co_await dialog.ShowAsync() != ContentDialogResult::Primary) {
    co_return false;
  }

  auto settings = kneeboard->GetAppSettings();
  settings.mPluginApprovals[plugin.mID] = plugin.mPermissions;
  co_await kneeboard->SetAppSettings(settings);
  // Saving settings doesn't reschedule plugins
  kneeboard->GetPluginRuntime()->Reschedule();
  co_return true;
}

}// namespace OpenKneeboard

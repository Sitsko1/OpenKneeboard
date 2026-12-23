// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "PluginActions.h"
// clang-format on

#include "AddAppMenu.h"
#include "InstallPlugin.h"

#include <OpenKneeboard/AppSettings.hpp>
#include <OpenKneeboard/EndlessNotebookTab.hpp>
#include <OpenKneeboard/Filesystem.hpp>
#include <OpenKneeboard/FolderTab.hpp>
#include <OpenKneeboard/IHasDisposeAsync.hpp>
#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/KneeboardText.hpp>
#include <OpenKneeboard/LaunchURI.hpp>
#include <OpenKneeboard/PluginApproval.hpp>
#include <OpenKneeboard/PluginInstallText.hpp>
#include <OpenKneeboard/PluginRuntime.hpp>
#include <OpenKneeboard/PluginStore.hpp>
#include <OpenKneeboard/PluginTab.hpp>
#include <OpenKneeboard/Settings.hpp>
#include <OpenKneeboard/SingleFileTab.hpp>
#include <OpenKneeboard/TabsList.hpp>

#include <OpenKneeboard/semver.hpp>
#include <OpenKneeboard/utf8.hpp>
#include <OpenKneeboard/version.hpp>

#include <winrt/Microsoft.UI.Xaml.Controls.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <ranges>

using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;

namespace OpenKneeboard {

namespace {

using Tabs = std::vector<std::shared_ptr<ITab>>;

Guids GetIDs(const Tabs& tabs) {
  return tabs | std::views::transform(&ITab::GetPersistentID)
    | std::ranges::to<Guids>();
}

std::vector<std::string> GetTitles(const Tabs& tabs) {
  return tabs | std::views::transform(&ITab::GetTitle)
    | std::ranges::to<std::vector<std::string>>();
}

Tabs GetPluginTabs(KneeboardState* kneeboard, const Plugin& plugin) {
  Tabs ret;
  for (auto& tab: kneeboard->GetTabsList()->GetTabs()) {
    const auto pluginTab = std::dynamic_pointer_cast<PluginTab>(tab);
    if (
      pluginTab
      && std::ranges::contains(
        plugin.mTabTypes,
        pluginTab->GetPluginTabTypeID(),
        &Plugin::TabType::mID)) {
      ret.push_back(tab);
    }
  }
  return ret;
}

bool IsApproved(KneeboardState* kneeboard, const Plugin& plugin) {
  const auto approvals = kneeboard->GetAppSettings().mPluginApprovals;
  const auto it = approvals.find(plugin.mID);
  return it != approvals.end() && IsCoveredBy(plugin.mPermissions, it->second);
}

winrt::guid GetActiveProfile(KneeboardState* kneeboard) {
  return kneeboard->GetProfileSettings().mActiveProfile;
}

Settings LoadSavedSettings(KneeboardState* kneeboard) {
  const auto profiles = kneeboard->GetProfileSettings();
  return Settings::Load(profiles.mDefaultProfile, profiles.mActiveProfile);
}

/// Saving doesn't report failures, so this reads the file back.
bool AreSaved(KneeboardState* kneeboard, const Guids& apps) {
  const auto saved = LoadSavedSettings(kneeboard).mTabs;
  return std::ranges::all_of(apps, [&](const auto& app) {
    return std::ranges::contains(saved, app, &GetSavedAppID);
  });
}

ContentDialog MakeDialog(
  const XamlRoot& xamlRoot,
  std::string_view title,
  std::string_view message) {
  TextBlock text;
  text.Text(winrt::to_hstring(message));
  text.TextWrapping(TextWrapping::Wrap);
  ContentDialog dialog;
  dialog.XamlRoot(xamlRoot);
  dialog.Title(winrt::box_value(winrt::to_hstring(title)));
  dialog.Content(text);
  dialog.CloseButtonText(_(L"Cancel"));
  dialog.DefaultButton(ContentDialogButton::Close);
  return dialog;
}

task<void>
ShowMessage(XamlRoot xamlRoot, std::string title, std::string message) {
  auto dialog = MakeDialog(xamlRoot, title, message);
  dialog.CloseButtonText(_(L"OK"));
  co_await dialog.ShowAsync();
}

std::string CheckFolderText() {
  return std::format(
    _("Check that OpenKneeboard can write to '{}', then try again."),
    to_utf8(Filesystem::GetSettingsDirectory().wstring()));
}

/// Stores the apps' settings as removed apps. If this returns false, the apps
/// must stay, as removing them would lose their settings.
task<bool> KeepSettings(
  XamlRoot xamlRoot,
  audited_ptr<KneeboardState> kneeboard,
  std::vector<nlohmann::json> entries,
  const winrt::guid profile) {
  const auto before = kneeboard->GetKneeboards();
  auto kneeboards = before;
  for (const auto& entry: entries) {
    KeepRemovedApp(kneeboards, entry);
  }
  co_await kneeboard->SetKneeboards(kneeboards);
  if (GetActiveProfile(kneeboard.get()) != profile) {
    co_await ShowSomethingChanged(xamlRoot);
    co_return false;
  }

  // Saving doesn't report failures, so read them back
  const auto saved =
    LoadSavedSettings(kneeboard.get()).mKneeboardApps.mRemovedApps;
  if (std::ranges::all_of(entries, [&](const auto& entry) {
        return entry.is_object() && std::ranges::contains(saved, entry);
      })) {
    co_return true;
  }
  co_await kneeboard->SetKneeboards(before);
  co_await ShowMessage(
    xamlRoot,
    _("Nothing was removed"),
    _("OpenKneeboard couldn't save the settings you want to keep. ")
      + CheckFolderText());
  co_return false;
}

/// `profile` is the one the user was asked about.
task<bool> RemoveApps(
  XamlRoot xamlRoot,
  audited_ptr<KneeboardState> kneeboard,
  Tabs apps,
  RemoveChoice choice,
  const winrt::guid profile) {
  if (choice == RemoveChoice::Cancel) {
    co_return false;
  }
  const auto tabsList = kneeboard->GetTabsList();
  auto tabs = tabsList->GetTabs();
  if (
    GetActiveProfile(kneeboard.get()) != profile
    || !std::ranges::all_of(apps, [&](const auto& app) {
         return std::ranges::contains(tabs, app);
       })) {
    co_await ShowSomethingChanged(xamlRoot);
    co_return false;
  }

  const auto savedTabs = tabsList->GetSettings();
  if (choice == RemoveChoice::KeepSettings) {
    // First, so stopping halfway leaves them in both places, not in neither
    auto entries = apps | std::views::transform([&](const auto& app) {
                     return tabsList->GetTabSettings(app);
                   })
      | std::ranges::to<std::vector>();
    if (!co_await KeepSettings(
          xamlRoot, kneeboard, std::move(entries), profile)) {
      co_return false;
    }
  }

  std::erase_if(
    tabs, [&](const auto& tab) { return std::ranges::contains(apps, tab); });
  co_await tabsList->SetTabs(tabs);

  // Closing them takes a while, and a bound button can switch profile meanwhile
  if (
    choice == RemoveChoice::DeleteSettings
    && GetActiveProfile(kneeboard.get()) == profile) {
    auto kneeboards = kneeboard->GetKneeboards();
    // The choice isn't about a different app kept earlier with the same ID
    SeparateRemovedApps(kneeboards, savedTabs);
    for (const auto& id: GetIDs(apps)) {
      RemoveAppFromKneeboards(kneeboards, id);
    }
    co_await kneeboard->SetKneeboards(kneeboards);
  }
  co_return true;
}

}// namespace

task<void> ShowSomethingChanged(XamlRoot xamlRoot, std::string title) {
  const auto message = std::format(
    _("{} because your apps, kneeboards or profile changed. Try again."),
    title);
  co_await ShowMessage(xamlRoot, title, message);
}

std::optional<Plugin> FindPlugin(KneeboardState* kneeboard, const ITab& tab) {
  const auto pluginTab = dynamic_cast<const PluginTab*>(&tab);
  if (!pluginTab) {
    return std::nullopt;
  }
  for (auto& plugin: kneeboard->GetPluginStore()->GetPlugins()) {
    if (
      std::ranges::contains(
        plugin.mTabTypes,
        pluginTab->GetPluginTabTypeID(),
        &Plugin::TabType::mID)) {
      return plugin;
    }
  }
  return std::nullopt;
}

bool IsOwnInstall(const Plugin& plugin) {
  const auto root = Filesystem::GetInstalledPluginsDirectory();
  const auto dir = plugin.mJSONPath.parent_path();
  return !plugin.mJSONPath.empty() && dir.parent_path() == root;
}

task<void> RevokePluginApproval(KneeboardState* kneeboard, Plugin plugin) {
  auto settings = kneeboard->GetAppSettings();
  if (!settings.mPluginApprovals.erase(plugin.mID)) {
    co_return;
  }
  co_await kneeboard->SetAppSettings(settings);
  // Saving settings doesn't reschedule plugins; this stops its back end.
  kneeboard->GetPluginRuntime()->Reschedule();
}

PluginDescription DescribePlugin(
  KneeboardState* kneeboard,
  const Plugin& plugin) {
  PluginDescription ret {
    .mVersion = std::format(
      _("Version {}"),
      PluginDisplayText(plugin.mMetadata.mPluginReadableVersion)),
    .mIsApproved = IsApproved(kneeboard, plugin),
    .mHasApproval =
      kneeboard->GetAppSettings().mPluginApprovals.contains(plugin.mID),
  };
  if (!plugin.mMetadata.mAuthor.empty()) {
    ret.mVersion +=
      std::format(_(" by {}"), PluginDisplayText(plugin.mMetadata.mAuthor));
  }
  ret.mPermissions = ret.mIsApproved ? _("This plugin can:")
                                     : _("If you approve it, this plugin can:");
  for (const auto& line: PermissionLines(plugin.mPermissions)) {
    ret.mPermissions += "\n\u2022 " + line;
  }
  return ret;
}

task<void> ShowPluginPermissions(
  XamlRoot xamlRoot,
  audited_ptr<KneeboardState> kneeboard,
  Plugin plugin) {
  const auto description = DescribePlugin(kneeboard.get(), plugin);
  auto text = description.mVersion + "\n\n";
  if (plugin.HasComponent()) {
    text += std::format(
      "{}\n\n{}",
      description.mIsApproved ? _("Approved") : _("Not approved yet"),
      description.mPermissions);
  } else {
    text += _("It only has pages, so it doesn't need your approval.");
  }
  auto dialog = MakeDialog(
    xamlRoot,
    std::format(
      _("Permissions of {}"), PluginDisplayText(plugin.mMetadata.mPluginName)),
    text);
  dialog.CloseButtonText(_(L"Close"));
  if (description.mHasApproval) {
    dialog.PrimaryButtonText(_(L"Revoke approval"));
  }
  if (co_await dialog.ShowAsync() == ContentDialogResult::Primary) {
    co_await RevokePluginApproval(kneeboard.get(), plugin);
  }
}

task<RemoveChoice> AskHowToRemove(
  XamlRoot xamlRoot,
  std::string title,
  std::string message,
  std::string verb) {
  auto dialog = MakeDialog(xamlRoot, title, message);
  // The default width cuts off three buttons with this much text
  dialog.Resources().Insert(
    winrt::box_value(L"ContentDialogMaxWidth"), winrt::box_value(680.0));
  dialog.PrimaryButtonText(
    winrt::to_hstring(std::format(_("{}, keep settings"), verb)));
  dialog.SecondaryButtonText(
    winrt::to_hstring(std::format(_("{} and delete settings"), verb)));
  switch (co_await dialog.ShowAsync()) {
    case ContentDialogResult::Primary:
      co_return RemoveChoice::KeepSettings;
    case ContentDialogResult::Secondary:
      co_return RemoveChoice::DeleteSettings;
    default:
      co_return RemoveChoice::Cancel;
  }
}

task<bool> RemoveApp(
  XamlRoot xamlRoot,
  audited_ptr<KneeboardState> kneeboard,
  std::shared_ptr<ITab> tab) {
  const auto hasOriginalFile = std::dynamic_pointer_cast<SingleFileTab>(tab)
    || std::dynamic_pointer_cast<FolderTab>(tab)
    || std::dynamic_pointer_cast<EndlessNotebookTab>(tab);
  const auto profile = GetActiveProfile(kneeboard.get());
  const auto choice = co_await AskHowToRemove(
    xamlRoot,
    std::format(_("Remove {}?"), tab->GetTitle()),
    RemoveAppText(
      GetKneeboardNames(
        kneeboard->GetKneeboards(),
        {tab->GetPersistentID()},
        GetIDs(kneeboard->GetTabsList()->GetTabs())),
      hasOriginalFile));
  co_return co_await RemoveApps(xamlRoot, kneeboard, {tab}, choice, profile);
}

task<bool> UninstallPlugin(
  XamlRoot xamlRoot,
  audited_ptr<KneeboardState> kneeboard,
  Plugin plugin) {
  const auto title = std::format(
    _("Uninstall {}?"), PluginDisplayText(plugin.mMetadata.mPluginName));
  const auto apps = GetPluginTabs(kneeboard.get(), plugin);
  const auto profile = GetActiveProfile(kneeboard.get());

  auto choice = RemoveChoice::Cancel;
  if (apps.empty()) {
    auto dialog = MakeDialog(
      xamlRoot,
      title,
      _("Profiles with their own apps from this plugin keep them, but they "
        "stop working until you install it again. Files the plugin saved are "
        "kept. To update a plugin, install the new version over this one."));
    dialog.PrimaryButtonText(_(L"Uninstall"));
    if (co_await dialog.ShowAsync() != ContentDialogResult::Primary) {
      co_return false;
    }
  } else {
    choice = co_await AskHowToRemove(
      xamlRoot,
      title,
      UninstallPluginText(
        GetTitles(apps),
        GetKneeboardNames(
          kneeboard->GetKneeboards(),
          GetIDs(apps),
          GetIDs(kneeboard->GetTabsList()->GetTabs()))));
    if (choice == RemoveChoice::Cancel) {
      co_return false;
    }
  }
  // The question was about the apps in this profile
  if (
    GetActiveProfile(kneeboard.get()) != profile
    || GetPluginTabs(kneeboard.get(), plugin) != apps) {
    co_await ShowSomethingChanged(xamlRoot);
    co_return false;
  }
  // Before the plugin goes: its apps lose their pages with it
  if (
    !apps.empty()
    && !co_await RemoveApps(xamlRoot, kneeboard, apps, choice, profile)) {
    co_return false;
  }

  // Forget it first, so its back end stops before its files go.
  kneeboard->GetPluginStore()->Remove(plugin.mID);
  auto settings = kneeboard->GetAppSettings();
  if (settings.mPluginApprovals.erase(plugin.mID)) {
    co_await kneeboard->SetAppSettings(settings);
  }
  kneeboard->GetPluginRuntime()->Reschedule();

  // Only if the profile was switched meanwhile: they show "Plugin Not
  // Installed".
  for (const auto& tab: GetPluginTabs(kneeboard.get(), plugin)) {
    co_await tab->Reload();
  }

  std::error_code ec;
  std::filesystem::remove_all(plugin.mJSONPath.parent_path(), ec);
  if (ec) {
    co_await ShowMessage(
      xamlRoot,
      _("Some files were not removed"),
      std::format(
        _("OpenKneeboard no longer loads the plugin, but couldn't delete "
          "'{}': {}"),
        to_utf8(plugin.mJSONPath.parent_path().wstring()),
        ec.message()));
  }
  co_return true;
}

task<bool> RestoreDefaultApps(
  XamlRoot xamlRoot,
  audited_ptr<KneeboardState> kneeboard) {
  const auto tabsList = kneeboard->GetTabsList();
  const auto profiles = kneeboard->GetProfileSettings();
  const auto isDefault = profiles.mActiveProfile == profiles.mDefaultProfile;

  const std::string message = isDefault
    ? _("This replaces all apps in this profile with the ones OpenKneeboard "
        "starts with. Kneeboards left without apps will show all of them.")
    : _("This replaces this profile's apps with the ones in Default. "
        "Kneeboards left without apps will show all of them.");
  const auto choice = co_await AskHowToRemove(
    xamlRoot,
    _("Restore default apps?"),
    message
      + _(
        " Apps that don't come back unchanged go to Removed apps if you keep "
        "settings, and are deleted if you don't."),
    _("Replace"));
  if (choice == RemoveChoice::Cancel) {
    co_return false;
  }
  if (GetActiveProfile(kneeboard.get()) != profiles.mActiveProfile) {
    co_await ShowSomethingChanged(xamlRoot);
    co_return false;
  }

  if (choice == RemoveChoice::KeepSettings) {
    // All of them: which ones come back is only known afterward
    if (!co_await KeepSettings(
          xamlRoot,
          kneeboard,
          tabsList->GetSettings().get<std::vector<nlohmann::json>>(),
          profiles.mActiveProfile)) {
      co_return false;
    }
  }
  co_await kneeboard->ResetTabsSettings();
  if (GetActiveProfile(kneeboard.get()) != profiles.mActiveProfile) {
    co_return true;
  }

  auto kneeboards = kneeboard->GetKneeboards();
  SeparateRemovedApps(kneeboards, tabsList->GetSettings());
  DropMissingApps(kneeboards, GetIDs(tabsList->GetTabs()));
  co_await kneeboard->SetKneeboards(kneeboards);
  co_return true;
}

task<void> DiscardApp(std::shared_ptr<ITab> app) {
  if (const auto it = std::dynamic_pointer_cast<IHasDisposeAsync>(app)) {
    co_await it->DisposeAsync();
  }
}

task<std::optional<winrt::guid>> RestoreApp(
  audited_ptr<KneeboardState> kneeboard,
  const winrt::guid app,
  const winrt::guid profile) {
  if (GetActiveProfile(kneeboard.get()) != profile) {
    co_return std::nullopt;
  }
  const auto tabsList = kneeboard->GetTabsList();
  auto kneeboards = kneeboard->GetKneeboards();
  const auto removed = TakeRemovedApp(kneeboards, app);
  if (!removed) {
    co_return std::nullopt;
  }

  auto restored = app;
  if (const auto entry = GetAppToRestore(*removed, tabsList->GetSettings())) {
    std::shared_ptr<ITab> tab;
    try {
      tab = co_await tabsList->LoadTabFromJSON(*entry);
    } catch (const std::exception&) {
      // Already logged
    } catch (const winrt::hresult_error&) {}
    // Loading takes a while: it may have been restored or deleted, or the
    // profile switched
    kneeboards = kneeboard->GetKneeboards();
    if (
      !tab || GetActiveProfile(kneeboard.get()) != profile
      || TakeRemovedApp(kneeboards, app) != removed) {
      co_await DiscardApp(tab);
      co_return std::nullopt;
    }
    auto tabs = tabsList->GetTabs();
    tabs.push_back(tab);
    co_await tabsList->SetTabs(tabs);
    restored = tab->GetPersistentID();
  } else {
    // Already back, but perhaps that couldn't be saved. This tries it again.
    co_await kneeboard->SetKneeboards(kneeboard->GetKneeboards());
  }
  if (!AreSaved(kneeboard.get(), {restored})) {
    co_return std::nullopt;
  }
  co_await kneeboard->SetKneeboards(kneeboards);
  co_return restored;
}

task<Guids> RestoreApps(
  XamlRoot xamlRoot,
  audited_ptr<KneeboardState> kneeboard,
  std::vector<winrt::guid> apps,
  const winrt::guid profile) {
  const auto removed = kneeboard->GetKneeboards().mApps.mRemovedApps;
  Guids restored;
  std::vector<std::string> restoredNames;
  std::vector<std::string> otherNames;
  for (const auto& app: apps) {
    const auto id = co_await RestoreApp(kneeboard, app, profile);
    if (id) {
      restored.push_back(*id);
    }
    if (
      const auto it = std::ranges::find(removed, app, &GetSavedAppID);
      it != removed.end()) {
      (id ? restoredNames : otherNames).push_back(GetSavedAppTitle(*it));
    }
  }
  if (restored.size() == apps.size()) {
    co_return restored;
  }
  if (GetActiveProfile(kneeboard.get()) != profile) {
    if (restored.empty()) {
      co_await ShowSomethingChanged(xamlRoot, _("Nothing was restored"));
    } else {
      co_await ShowMessage(
        xamlRoot,
        _("Couldn't restore everything"),
        PartlyRestoredText(restoredNames, otherNames));
    }
    co_return restored;
  }
  if (AreSaved(kneeboard.get(), GetIDs(kneeboard->GetTabsList()->GetTabs()))) {
    co_await ShowMessage(
      xamlRoot,
      _("Couldn't restore everything"),
      _("What couldn't be restored is still in Removed apps, with its "
        "settings."));
  } else {
    co_await ShowMessage(
      xamlRoot,
      _("Couldn't save what you restored"),
      _("Restored apps will be gone after a restart, but their settings stay "
        "in Removed apps. ")
        + CheckFolderText());
  }
  co_return restored;
}

task<bool> DeleteRemovedApp(
  XamlRoot xamlRoot,
  audited_ptr<KneeboardState> kneeboard,
  const winrt::guid app,
  const winrt::guid profile) {
  if (GetActiveProfile(kneeboard.get()) != profile) {
    co_await ShowSomethingChanged(xamlRoot);
    co_return false;
  }
  auto kneeboards = kneeboard->GetKneeboards();
  const auto removed = TakeRemovedApp(kneeboards, app);
  if (!removed) {
    co_return false;
  }
  // The places belong to an app in the profile, if it has the same ID
  const auto isInProfile = [&]() {
    return std::ranges::contains(
      GetIDs(kneeboard->GetTabsList()->GetTabs()), app);
  };
  const auto keepPlaces = isInProfile();
  auto dialog = MakeDialog(
    xamlRoot,
    std::format(_("Delete the settings of {}?"), GetSavedAppTitle(*removed)),
    keepPlaces
      ? _("This deletes its kept settings and bookmarks. The same app in "
          "this profile stays, with its places on kneeboards. You can't undo "
          "this.")
      : _("This deletes its settings, bookmarks and places on kneeboards. You "
          "can't undo this."));
  dialog.PrimaryButtonText(_(L"Delete settings"));
  if (co_await dialog.ShowAsync() != ContentDialogResult::Primary) {
    co_return false;
  }

  kneeboards = kneeboard->GetKneeboards();
  if (
    GetActiveProfile(kneeboard.get()) != profile
    || TakeRemovedApp(kneeboards, app) != removed
    || isInProfile() != keepPlaces) {
    co_await ShowSomethingChanged(xamlRoot);
    co_return false;
  }
  if (!keepPlaces) {
    RemoveAppFromKneeboards(kneeboards, app);
  }
  co_await kneeboard->SetKneeboards(kneeboards);
  co_return true;
}

AppProblem GetAppProblem(
  KneeboardState* kneeboard,
  const std::shared_ptr<ITab>& tab) {
  // ponytail: asks the file system on the UI thread; a path on a network drive
  // that's gone can be slow.
  const auto file = [](const auto& it) {
    std::error_code ec;
    return std::filesystem::exists(it->GetPath(), ec) ? AppProblem::None
                                                      : AppProblem::FileMissing;
  };
  if (const auto it = std::dynamic_pointer_cast<SingleFileTab>(tab)) {
    return file(it);
  }
  if (const auto it = std::dynamic_pointer_cast<FolderTab>(tab)) {
    return file(it);
  }
  if (const auto it = std::dynamic_pointer_cast<EndlessNotebookTab>(tab)) {
    return file(it);
  }
  if (!std::dynamic_pointer_cast<PluginTab>(tab)) {
    return AppProblem::None;
  }

  const auto plugin = FindPlugin(kneeboard, *tab);
  if (!plugin) {
    return AppProblem::PluginMissing;
  }
  if (
    CompareVersions(plugin->mMetadata.mOKBMinimumVersion, Version::ReleaseName)
    == ThreeWayCompareResult::GreaterThan) {
    return AppProblem::PluginTooNew;
  }
  if (plugin->HasComponent() && !IsApproved(kneeboard, *plugin)) {
    return AppProblem::NeedsApproval;
  }
  return AppProblem::None;
}

std::filesystem::path GetAppPath(const std::shared_ptr<ITab>& tab) {
  if (const auto it = std::dynamic_pointer_cast<SingleFileTab>(tab)) {
    return it->GetPath();
  }
  if (const auto it = std::dynamic_pointer_cast<FolderTab>(tab)) {
    return it->GetPath();
  }
  if (const auto it = std::dynamic_pointer_cast<EndlessNotebookTab>(tab)) {
    return it->GetPath();
  }
  return {};
}

AppProblemText DescribeAppProblem(
  KneeboardState* kneeboard,
  const std::shared_ptr<ITab>& tab) {
  switch (GetAppProblem(kneeboard, tab)) {
    case AppProblem::None:
      break;
    case AppProblem::FileMissing:
      return {
        std::format(
          _("Can't find {}"), to_utf8(GetAppPath(tab).filename().wstring())),
        std::dynamic_pointer_cast<FolderTab>(tab) ? _("Choose another folder")
                                                  : _("Choose another file"),
      };
    case AppProblem::PluginMissing:
      return {_("Its plugin isn't installed"), _("Install a plugin\u2026")};
    case AppProblem::PluginTooNew:
      return {_("Its plugin needs a newer version of OpenKneeboard"), {}};
    case AppProblem::NeedsApproval:
      return {DescribePluginStatus(kneeboard, tab), _("Approve\u2026")};
  }
  return {};
}

task<void> FixAppProblem(
  XamlRoot xamlRoot,
  audited_ptr<KneeboardState> kneeboard,
  std::shared_ptr<ITab> tab) {
  switch (GetAppProblem(kneeboard.get(), tab)) {
    case AppProblem::FileMissing:
      if (!co_await ChooseAnotherFile(kneeboard, tab)) {
        co_await ShowSomethingChanged(xamlRoot, _("Nothing was updated"));
      }
      break;
    case AppProblem::PluginMissing:
      co_await PickAndInstallPlugin(kneeboard, xamlRoot);
      break;
    case AppProblem::NeedsApproval:
      if (const auto plugin = FindPlugin(kneeboard.get(), *tab)) {
        co_await ApprovePluginPermissions(xamlRoot, kneeboard.get(), *plugin);
      }
      break;
    default:
      break;
  }
}

std::string GetAppGlyph(const std::shared_ptr<ITab>& tab) {
  auto glyph = tab->GetGlyph();
  if (glyph.empty() && !GetAppPath(tab).empty()) {
    glyph = SingleFileTab::GetStaticGlyph();
  }
  return glyph;
}

void ShowOnKneeboard(
  KneeboardState* kneeboard,
  const winrt::guid& id,
  const ITab::RuntimeID app) {
  kneeboard->EnqueueOrderedEvent([kneeboard, id, app]() -> task<void> {
    kneeboard->ShowOnKneeboard(id, app);
    co_return;
  });
}

task<void> RenameBookmark(
  XamlRoot xamlRoot,
  audited_ptr<KneeboardState> kneeboard,
  std::shared_ptr<ITab> tab,
  Bookmark bookmark,
  std::string title) {
  winrt::OpenKneeboardApp::RenameTabDialog dialog;
  dialog.XamlRoot(xamlRoot);
  dialog.TabTitle(winrt::to_hstring(title));
  dialog.Prompt(_(L"What would you like to rename this bookmark to?"));
  if (co_await dialog.ShowAsync() != ContentDialogResult::Primary) {
    co_return;
  }
  const auto newTitle = winrt::to_string(dialog.TabTitle());
  if (newTitle.empty()) {
    co_return;
  }

  // Switching profile replaces every tab
  auto bookmarks = tab->GetBookmarks();
  const auto it =
    std::ranges::find(bookmarks, bookmark.mPageID, &Bookmark::mPageID);
  if (
    it == bookmarks.end()
    || !std::ranges::contains(kneeboard->GetTabsList()->GetTabs(), tab)) {
    co_await ShowSomethingChanged(xamlRoot, _("Nothing was renamed"));
    co_return;
  }
  it->mTitle = newTitle;
  tab->SetBookmarks(bookmarks);
}

task<void> OfferToAssignPluginApps(
  audited_ptr<KneeboardState> kneeboard,
  Guids apps) {
  const auto app = FindAppOnNoKneeboard(
    kneeboard->GetKneeboards(),
    apps,
    GetIDs(kneeboard->GetTabsList()->GetTabs()));
  if (!app) {
    co_return;
  }
  // A URI has no braces
  auto target = AssignAppsTarget {.mApp = app}.ToString();
  std::erase_if(target, [](const char it) { return it == '{' || it == '}'; });
  co_await LaunchURI(
    std::format(
      "{}:///{}{}",
      SpecialURIs::Scheme,
      SpecialURIs::Paths::AssignApps,
      target));
}

std::string DescribePluginStatus(
  KneeboardState* kneeboard,
  const std::shared_ptr<ITab>& tab) {
  const auto plugin = FindPlugin(kneeboard, *tab);
  if (!(plugin && plugin->HasComponent())) {
    return {};
  }
  // Not from the runtime: it doesn't look at plugins that aren't on a kneeboard
  if (!IsApproved(kneeboard, *plugin)) {
    return _("Not running: needs your approval");
  }
  const auto shown = GetAppsOnKneeboards(
    kneeboard->GetKneeboards(), GetIDs(kneeboard->GetTabsList()->GetTabs()));
  if (
    std::ranges::none_of(
      GetIDs(GetPluginTabs(kneeboard, *plugin)),
      [&](const auto& id) { return shown.contains(id); })) {
    return _("Not running: add it to a kneeboard");
  }
  const auto status = kneeboard->GetPluginRuntime()->GetStatus(plugin->mID);
  switch (status.mState) {
    case PluginRuntime::State::Stopped:
      return std::format(
        _("Stopped: {}"), PluginDisplayText(status.mStoppedReason));
    case PluginRuntime::State::Running:
      return _("Running");
    default:
      return _("Starts with your next mission");
  }
}

}// namespace OpenKneeboard

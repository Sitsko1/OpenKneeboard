// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

// clang-format off
#include "pch.h"
// clang-format on

#include <OpenKneeboard/Bookmark.hpp>
#include <OpenKneeboard/ITab.hpp>
#include <OpenKneeboard/KneeboardApps.hpp>

#include <OpenKneeboard/audited_ptr.hpp>
#include <OpenKneeboard/task.hpp>
#include <OpenKneeboard/utf8.hpp>

#include <shims/winrt/base.h>

#include <winrt/Microsoft.UI.Xaml.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace OpenKneeboard {

class ITab;
class KneeboardState;
}// namespace OpenKneeboard

#include <OpenKneeboard/Plugin.hpp>

namespace OpenKneeboard {

/// Only plugins in our own install folder can be deleted; registry-listed
/// plugins belong to whatever installed them.
bool IsOwnInstall(const Plugin&);
task<void> RevokePluginApproval(KneeboardState*, Plugin);

struct PluginDescription {
  std::string mVersion;
  std::string mPermissions;
  bool mIsApproved {false};
  /// Which may be for an older version, that asked for less
  bool mHasApproval {false};
};
PluginDescription DescribePlugin(KneeboardState*, const Plugin&);

/// For any plugin, as only those with an app in this profile have a page
task<void> ShowPluginPermissions(
  winrt::Microsoft::UI::Xaml::XamlRoot,
  audited_ptr<KneeboardState>,
  Plugin);

/// After a dialog: what it asked about is no longer the same. `title` says what
/// didn't happen.
task<void> ShowSomethingChanged(
  winrt::Microsoft::UI::Xaml::XamlRoot,
  std::string title = _("Nothing was removed"));

enum class RemoveChoice { Cancel, KeepSettings, DeleteSettings };
/// Everything that removes an app asks this first. `verb` starts the buttons:
/// "Remove, keep settings" and "Remove and delete settings".
task<RemoveChoice> AskHowToRemove(
  winrt::Microsoft::UI::Xaml::XamlRoot,
  std::string title,
  std::string message,
  std::string verb = "Remove");

// These return whether they did it.

task<bool> RemoveApp(
  winrt::Microsoft::UI::Xaml::XamlRoot,
  audited_ptr<KneeboardState>,
  std::shared_ptr<ITab>);
/// Also removes its apps from the active profile.
task<bool> UninstallPlugin(
  winrt::Microsoft::UI::Xaml::XamlRoot,
  audited_ptr<KneeboardState>,
  Plugin);
task<bool> RestoreDefaultApps(
  winrt::Microsoft::UI::Xaml::XamlRoot,
  audited_ptr<KneeboardState>);

/// A loaded app that isn't added to a profile. Without this, destroying it is a
/// fatal error.
task<void> DiscardApp(std::shared_ptr<ITab>);

/// From `mRemovedApps`. The entry stays there unless the app is back and
/// saved.
/// Returns its ID, which is a new one if `app` was taken.
/// Does nothing in another profile than `profile`: a copied one has the same
/// removed apps.
task<std::optional<winrt::guid>>
RestoreApp(audited_ptr<KneeboardState>, winrt::guid app, winrt::guid profile);
/// `RestoreApp` for each, and says so if it doesn't work. Returns the restored
/// ones. `profile` is the one the user chose them in.
task<Guids> RestoreApps(
  winrt::Microsoft::UI::Xaml::XamlRoot,
  audited_ptr<KneeboardState>,
  std::vector<winrt::guid>,
  winrt::guid profile);
task<bool> DeleteRemovedApp(
  winrt::Microsoft::UI::Xaml::XamlRoot,
  audited_ptr<KneeboardState>,
  winrt::guid app,
  winrt::guid profile);

enum class AppProblem {
  None,
  FileMissing,
  PluginMissing,
  PluginTooNew,
  NeedsApproval,
};
AppProblem GetAppProblem(KneeboardState*, const std::shared_ptr<ITab>&);

struct AppProblemText {
  /// Empty if there's no problem
  std::string mProblem;
  /// The button that calls `FixAppProblem`; empty if that can't fix it
  std::string mFix;
};
AppProblemText DescribeAppProblem(
  KneeboardState*,
  const std::shared_ptr<ITab>&);
task<void> FixAppProblem(
  winrt::Microsoft::UI::Xaml::XamlRoot,
  audited_ptr<KneeboardState>,
  std::shared_ptr<ITab>);

/// For apps that show a file or folder, else empty
std::filesystem::path GetAppPath(const std::shared_ptr<ITab>&);
/// Also for a file that can't be loaded, which has no icon of its own
std::string GetAppGlyph(const std::shared_ptr<ITab>&);

/// `KneeboardState::ShowOnKneeboard`, once that can't block the UI thread
void ShowOnKneeboard(
  KneeboardState*,
  const winrt::guid& kneeboard,
  ITab::RuntimeID app);

/// `title` is what the bookmark is called now, also if it has no title.
task<void> RenameBookmark(
  winrt::Microsoft::UI::Xaml::XamlRoot,
  audited_ptr<KneeboardState>,
  std::shared_ptr<ITab>,
  Bookmark,
  std::string title);

/// The installed plugin that has this app's type
std::optional<Plugin> FindPlugin(KneeboardState*, const ITab&);

/// After adding or restoring these apps of a plugin: they don't run until
/// they're on a kneeboard. Does nothing if all of them are on one.
task<void> OfferToAssignPluginApps(audited_ptr<KneeboardState>, Guids apps);

/// One line for plugins with a component, else empty.
std::string DescribePluginStatus(KneeboardState*, const std::shared_ptr<ITab>&);

}// namespace OpenKneeboard

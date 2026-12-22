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

#include <OpenKneeboard/audited_ptr.hpp>
#include <OpenKneeboard/task.hpp>

#include <shims/winrt/base.h>

#include <winrt/Microsoft.UI.Xaml.h>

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

/// From `mRemovedApps`. The entry stays there unless the app is back and
/// saved.
task<bool> RestoreApp(audited_ptr<KneeboardState>, winrt::guid app);
/// `RestoreApp` for each, and says so if it doesn't work.
task<void> RestoreApps(
  winrt::Microsoft::UI::Xaml::XamlRoot,
  audited_ptr<KneeboardState>,
  std::vector<winrt::guid>);
task<bool> DeleteRemovedApp(
  winrt::Microsoft::UI::Xaml::XamlRoot,
  audited_ptr<KneeboardState>,
  winrt::guid app);

enum class AppProblem {
  None,
  FileMissing,
  PluginMissing,
  PluginTooNew,
  NeedsApproval,
};
AppProblem GetAppProblem(KneeboardState*, const std::shared_ptr<ITab>&);

/// The installed plugin that has this app's type
std::optional<Plugin> FindPlugin(KneeboardState*, const ITab&);

/// One line for plugins with a component, else empty.
std::string DescribePluginStatus(KneeboardState*, const std::shared_ptr<ITab>&);

}// namespace OpenKneeboard

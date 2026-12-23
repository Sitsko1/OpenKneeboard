// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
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

#include <winrt/microsoft.ui.xaml.h>

#include <filesystem>
#include <future>
#include <memory>

namespace OpenKneeboard {

class KneeboardState;
struct Plugin;

task<void> InstallPlugin(
  audited_weak_ptr<KneeboardState>,
  winrt::Microsoft::UI::Xaml::XamlRoot,
  const wchar_t* const commandLine);

// The same install flow as `--plugin <path>`.
task<void> InstallPluginFromPath(
  audited_weak_ptr<KneeboardState>,
  winrt::Microsoft::UI::Xaml::XamlRoot,
  std::filesystem::path);

// Asks for the file first.
task<void> PickAndInstallPlugin(
  audited_weak_ptr<KneeboardState>,
  winrt::Microsoft::UI::Xaml::XamlRoot);

// Shows the same permission text as install; on confirm stores the approval
// (mPluginApprovals[plugin.mID] = plugin.mPermissions), saves settings and
// calls GetPluginRuntime()->Reschedule(). Returns whether the user approved.
task<bool> ApprovePluginPermissions(
  winrt::Microsoft::UI::Xaml::XamlRoot,
  KneeboardState*,
  const Plugin&);

}// namespace OpenKneeboard

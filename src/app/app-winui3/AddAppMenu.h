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

#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.h>

#include <functional>
#include <memory>
#include <vector>

namespace OpenKneeboard {

class ITab;
class KneeboardState;

/// App types, plugin app types, "Install a plugin…", "Installed plugins" and
/// "Removed apps". Filled each time it opens, so the last two are current.
/// Pages have no XamlRoot in their constructor, so it's fetched when an item is
/// clicked.
void FillAddAppMenu(
  winrt::Microsoft::UI::Xaml::Controls::MenuFlyout,
  std::function<winrt::Microsoft::UI::Xaml::XamlRoot()>,
  audited_ptr<KneeboardState>,
  std::function<task<void>(std::vector<std::shared_ptr<ITab>>)> addTabs);

/// For a file or folder app; does nothing for others.
///
/// Returns false if something was chosen, but the app is gone.
task<bool> ChooseAnotherFile(
  audited_ptr<KneeboardState>,
  std::shared_ptr<ITab>);

}// namespace OpenKneeboard

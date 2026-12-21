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

#include "PluginsSettingsPage.g.h"

#include <OpenKneeboard/Events.hpp>
#include <OpenKneeboard/Plugin.hpp>

namespace OpenKneeboard {
class KneeboardState;
};

namespace winrt::OpenKneeboardApp::implementation {
struct PluginsSettingsPage : PluginsSettingsPageT<PluginsSettingsPage>,
                             OpenKneeboard::EventReceiver {
  PluginsSettingsPage();
  ~PluginsSettingsPage();

  OpenKneeboard::fire_and_forget OnInstallClick(
    Windows::Foundation::IInspectable,
    Windows::Foundation::IInspectable);

  void OnNavigatedTo(
    const winrt::Microsoft::UI::Xaml::Navigation::NavigationEventArgs&);

 private:
  winrt::apartment_context mUIThread {};
  OpenKneeboard::audited_ptr<OpenKneeboard::KneeboardState> mKneeboard;

  // Scrolled into view once, when opened from a plugin's tab.
  std::string mFocusPluginID;

  OpenKneeboard::fire_and_forget Refresh();
  OpenKneeboard::fire_and_forget Approve(OpenKneeboard::Plugin);
  OpenKneeboard::fire_and_forget Revoke(OpenKneeboard::Plugin);
  OpenKneeboard::fire_and_forget Uninstall(OpenKneeboard::Plugin);
};
}// namespace winrt::OpenKneeboardApp::implementation
namespace winrt::OpenKneeboardApp::factory_implementation {
struct PluginsSettingsPage : PluginsSettingsPageT<
                               PluginsSettingsPage,
                               implementation::PluginsSettingsPage> {};
}// namespace winrt::OpenKneeboardApp::factory_implementation

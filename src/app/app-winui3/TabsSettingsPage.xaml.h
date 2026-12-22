// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

// clang-format off
#include "pch.h"
#include "TabsSettingsPage.g.h"
// clang-format on

#include "WithPropertyChangedEvent.h"

#include <OpenKneeboard/Events.hpp>

#include <OpenKneeboard/audited_ptr.hpp>
#include <OpenKneeboard/task.hpp>

#include <string>

namespace OpenKneeboard {
class ITab;
class KneeboardState;
}// namespace OpenKneeboard

using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Microsoft::UI::Xaml::Controls::Primitives;
using namespace winrt::Windows::Foundation::Collections;

namespace winrt::OpenKneeboardApp::implementation {
struct TabsSettingsPage : TabsSettingsPageT<TabsSettingsPage>,
                          OpenKneeboard::EventReceiver,
                          OpenKneeboard::WithPropertyChangedEvent {
  TabsSettingsPage();
  ~TabsSettingsPage() noexcept override;

  IVector<IInspectable> Tabs() noexcept;

  OpenKneeboard::fire_and_forget RestoreDefaults(
    IInspectable,
    RoutedEventArgs) noexcept;

  OpenKneeboard::fire_and_forget RemoveTab(IInspectable, RoutedEventArgs);
  OpenKneeboard::fire_and_forget ShowTabSettings(IInspectable, RoutedEventArgs);
  OpenKneeboard::fire_and_forget ShowDebugInfo(IInspectable, RoutedEventArgs);
  void CopyDebugInfo(const IInspectable&, const RoutedEventArgs&);

  OpenKneeboard::fire_and_forget OnTabsChanged(
    IInspectable,
    Windows::Foundation::Collections::IVectorChangedEventArgs) noexcept;

 private:
  void CreateAddTabMenu(const Button& button, FlyoutPlacementMode);

  static task<void> AddTabs(
    winrt::com_ptr<TabsSettingsPage>,
    std::vector<std::shared_ptr<OpenKneeboard::ITab>>);

  bool mUIIsChangingTabs = false;

  OpenKneeboard::audited_ptr<OpenKneeboard::KneeboardState> mKneeboard;
};

}// namespace winrt::OpenKneeboardApp::implementation
namespace winrt::OpenKneeboardApp::factory_implementation {
struct TabsSettingsPage
  : TabsSettingsPageT<TabsSettingsPage, implementation::TabsSettingsPage> {};

}// namespace winrt::OpenKneeboardApp::factory_implementation

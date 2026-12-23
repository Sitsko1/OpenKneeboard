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

#include "HomePage.g.h"

#include <OpenKneeboard/Events.hpp>

#include <OpenKneeboard/audited_ptr.hpp>

#include <winrt/Microsoft.UI.Xaml.Navigation.h>

namespace OpenKneeboard {
class KneeboardState;
}// namespace OpenKneeboard

namespace winrt::OpenKneeboardApp::implementation {

struct HomePage : HomePageT<HomePage>, OpenKneeboard::EventReceiver {
  using IInspectable = Windows::Foundation::IInspectable;

  HomePage();
  ~HomePage();

  void OnNavigatedFrom(
    const Microsoft::UI::Xaml::Navigation::NavigationEventArgs&);
  void OnTilesSizeChanged(
    const IInspectable&,
    const Microsoft::UI::Xaml::SizeChangedEventArgs&);
  void OnStartClick(const IInspectable&, const IInspectable&);
  void OnAppsClick(const IInspectable&, const IInspectable&);
  void OnKneeboardsClick(const IInspectable&, const IInspectable&);

 private:
  winrt::apartment_context mUIThread {};
  OpenKneeboard::audited_ptr<OpenKneeboard::KneeboardState> mKneeboard;

  std::ptrdiff_t mNextStep {};

  void Refresh();
  /// What's left to do before a kneeboard shows something
  void RefreshSteps();
  void RefreshApps();
  void RefreshKneeboards();
};

}// namespace winrt::OpenKneeboardApp::implementation
namespace winrt::OpenKneeboardApp::factory_implementation {
struct HomePage : HomePageT<HomePage, implementation::HomePage> {};
}// namespace winrt::OpenKneeboardApp::factory_implementation

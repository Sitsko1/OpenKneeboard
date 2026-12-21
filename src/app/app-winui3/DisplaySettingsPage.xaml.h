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

#include "DisplaySettingsPage.g.h"
#include "WithPropertyChangedEvent.h"

#include <OpenKneeboard/Events.hpp>

namespace OpenKneeboard {
class KneeboardState;
};

namespace winrt::OpenKneeboardApp::implementation {
struct DisplaySettingsPage
  : DisplaySettingsPageT<DisplaySettingsPage>,
    OpenKneeboard::WithPropertyChangedEventOnProfileChange<
      DisplaySettingsPage> {
  DisplaySettingsPage();
  ~DisplaySettingsPage();

  OpenKneeboard::fire_and_forget RestoreDefaults(
    Windows::Foundation::IInspectable,
    Windows::Foundation::IInspectable) noexcept;

  bool TintEnabled();
  OpenKneeboard::fire_and_forget TintEnabled(bool value);
  float TintBrightness();
  OpenKneeboard::fire_and_forget TintBrightness(float value);
  winrt::Windows::UI::Color Tint();
  OpenKneeboard::fire_and_forget Tint(winrt::Windows::UI::Color value);

  float TextPageFontSize();
  OpenKneeboard::fire_and_forget TextPageFontSize(float value);

  bool InGameHeader() const noexcept;
  OpenKneeboard::fire_and_forget InGameHeader(bool) noexcept;

  bool InGameFooter() const noexcept;
  OpenKneeboard::fire_and_forget InGameFooter(bool) noexcept;

  bool InGameFooterFrameCount() const noexcept;
  OpenKneeboard::fire_and_forget InGameFooterFrameCount(bool) noexcept;

 private:
  winrt::apartment_context mUIThread {};
  OpenKneeboard::audited_ptr<OpenKneeboard::KneeboardState> mKneeboard;
};
}// namespace winrt::OpenKneeboardApp::implementation
namespace winrt::OpenKneeboardApp::factory_implementation {
struct DisplaySettingsPage : DisplaySettingsPageT<
                               DisplaySettingsPage,
                               implementation::DisplaySettingsPage> {};
}// namespace winrt::OpenKneeboardApp::factory_implementation

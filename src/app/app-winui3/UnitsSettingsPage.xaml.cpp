// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "UnitsSettingsPage.xaml.h"
#include "UnitsSettingsPage.g.cpp"
// clang-format on

#include "Globals.h"

#include <OpenKneeboard/AppSettings.hpp>
#include <OpenKneeboard/KneeboardState.hpp>

using namespace OpenKneeboard;

namespace winrt::OpenKneeboardApp::implementation {

UnitsSettingsPage::UnitsSettingsPage() {
  InitializeComponent();
  mKneeboard = gKneeboard.lock();

  AddEventListener(
    mKneeboard->evUnitsChangedEvent,
    [](auto self) {
      self->mPropertyChangedEvent(
        *self, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs(L""));
    } | bind_refs_front(this)
      | bind_winrt_context(mUIThread));
}

UnitsSettingsPage::~UnitsSettingsPage() { this->RemoveAllEventListeners(); }

OpenKneeboard::fire_and_forget UnitsSettingsPage::RestoreDefaults(
  Windows::Foundation::IInspectable,
  Windows::Foundation::IInspectable) noexcept {
  auto settings = mKneeboard->GetAppSettings();
  if (settings.mUnits == UnitsSettings {}) {
    co_return;
  }
  settings.mUnits = {};
  co_await mKneeboard->SetAppSettings(settings);
}

#define UNITS_PROPERTY(NAME, FIELD, TYPE) \
  uint8_t UnitsSettingsPage::NAME() const noexcept { \
    return static_cast<uint8_t>(mKneeboard->GetAppSettings().mUnits.FIELD); \
  } \
  OpenKneeboard::fire_and_forget UnitsSettingsPage::NAME( \
    uint8_t rawValue) noexcept { \
    const auto value = static_cast<OpenKneeboard::TYPE>(rawValue); \
    auto settings = mKneeboard->GetAppSettings(); \
    if (settings.mUnits.FIELD == value) { \
      co_return; \
    } \
    settings.mUnits.FIELD = value; \
    co_await mKneeboard->SetAppSettings(settings); \
  }
UNITS_PROPERTY(DistanceUnit, mDistance, DistanceUnit)
UNITS_PROPERTY(AltitudeUnit, mAltitude, AltitudeUnit)
UNITS_PROPERTY(SpeedUnit, mSpeed, SpeedUnit)
UNITS_PROPERTY(FuelUnit, mFuel, FuelUnit)
#undef UNITS_PROPERTY

}// namespace winrt::OpenKneeboardApp::implementation

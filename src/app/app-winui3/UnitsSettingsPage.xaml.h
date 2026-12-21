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

#include "UnitsSettingsPage.g.h"
#include "WithPropertyChangedEvent.h"

#include <OpenKneeboard/Events.hpp>

namespace OpenKneeboard {
class KneeboardState;
};

namespace winrt::OpenKneeboardApp::implementation {
struct UnitsSettingsPage
  : UnitsSettingsPageT<UnitsSettingsPage>,
    OpenKneeboard::WithPropertyChangedEventOnProfileChange<UnitsSettingsPage> {
  UnitsSettingsPage();
  ~UnitsSettingsPage();

  OpenKneeboard::fire_and_forget RestoreDefaults(
    Windows::Foundation::IInspectable,
    Windows::Foundation::IInspectable) noexcept;

  uint8_t DistanceUnit() const noexcept;
  OpenKneeboard::fire_and_forget DistanceUnit(uint8_t value) noexcept;

  uint8_t AltitudeUnit() const noexcept;
  OpenKneeboard::fire_and_forget AltitudeUnit(uint8_t value) noexcept;

  uint8_t SpeedUnit() const noexcept;
  OpenKneeboard::fire_and_forget SpeedUnit(uint8_t value) noexcept;

  uint8_t FuelUnit() const noexcept;
  OpenKneeboard::fire_and_forget FuelUnit(uint8_t value) noexcept;

 private:
  winrt::apartment_context mUIThread {};
  OpenKneeboard::audited_ptr<OpenKneeboard::KneeboardState> mKneeboard;
};
}// namespace winrt::OpenKneeboardApp::implementation
namespace winrt::OpenKneeboardApp::factory_implementation {
struct UnitsSettingsPage : UnitsSettingsPageT<
                             UnitsSettingsPage,
                             implementation::UnitsSettingsPage> {};
}// namespace winrt::OpenKneeboardApp::factory_implementation

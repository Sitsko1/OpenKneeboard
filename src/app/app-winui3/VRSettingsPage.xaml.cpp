// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "VRSettingsPage.xaml.h"
#include "VRSettingsPage.g.cpp"
// clang-format on

#include "Globals.h"

#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/OpenXRMode.hpp>
#include <OpenKneeboard/RuntimeFiles.hpp>

#include <OpenKneeboard/utf8.hpp>

#include <filesystem>

using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Microsoft::UI::Xaml::Data;

namespace winrt::OpenKneeboardApp::implementation {

static const wchar_t gOpenXRLayerSubkey[] =
  L"SOFTWARE\\Khronos\\OpenXR\\1\\ApiLayers\\Implicit";

VRSettingsPage::VRSettingsPage() {
  this->InitializeComponent();
  mKneeboard = gKneeboard.lock();
}

VRSettingsPage::~VRSettingsPage() { this->RemoveAllEventListeners(); }

OpenKneeboard::fire_and_forget VRSettingsPage::RestoreDefaults(
  IInspectable,
  RoutedEventArgs) noexcept {
  ContentDialog dialog;
  dialog.XamlRoot(this->XamlRoot());
  dialog.Title(box_value(to_hstring(_("Restore defaults?"))));
  dialog.Content(box_value(to_hstring(
    _("This resets SteamVR support and changing the active kneeboard by "
      "looking. OpenXR support and your kneeboards stay as they are."))));
  dialog.PrimaryButtonText(to_hstring(_("Restore Defaults")));
  dialog.CloseButtonText(to_hstring(_("Cancel")));
  dialog.DefaultButton(ContentDialogButton::Close);

  if (co_await dialog.ShowAsync() != ContentDialogResult::Primary) {
    co_return;
  }

  co_await mKneeboard->RestoreVRPageDefaults();

  if (!mPropertyChangedEvent) {
    co_return;
  }

  mPropertyChangedEvent(*this, PropertyChangedEventArgs(L""));
}

bool VRSettingsPage::SteamVREnabled() {
  return mKneeboard->GetVRSettings().mEnableSteamVR;
}

OpenKneeboard::fire_and_forget VRSettingsPage::SteamVREnabled(bool enabled) {
  auto config = mKneeboard->GetVRSettings();
  config.mEnableSteamVR = enabled;
  co_await mKneeboard->SetVRSettings(config);
}

static bool IsOpenXRAPILayerEnabled(
  const std::filesystem::path& jsonPath,
  DWORD extraFlags) {
  DWORD data {};
  DWORD dataSize = sizeof(data);

  const auto result = RegGetValueW(
    HKEY_LOCAL_MACHINE,
    gOpenXRLayerSubkey,
    jsonPath.c_str(),
    RRF_RT_DWORD | extraFlags,
    nullptr,
    &data,
    &dataSize);

  if (result != ERROR_SUCCESS) {
    return false;
  }
  const auto disabled = static_cast<bool>(data);
  return !disabled;
}

bool VRSettingsPage::OpenXR64Enabled() noexcept {
  // Enabled if either implementation (C++ or Rust) is registered and enabled
  for (const auto file:
       {RuntimeFiles::OPENXR_64BIT_JSON,
        RuntimeFiles::OPENXR_64BIT_RUST_JSON}) {
    // A missing JSON is "not enabled"; the throwing overload would
    // terminate in this noexcept getter.
    std::error_code ec;
    const auto jsonPath = std::filesystem::canonical(
      RuntimeFiles::GetInstallationDirectory() / file, ec);
    if (ec) {
      continue;
    }
    if (IsOpenXRAPILayerEnabled(jsonPath, RRF_SUBKEY_WOW6464KEY)) {
      return true;
    }
  }
  return false;
}

bool VRSettingsPage::OpenXR32Enabled() noexcept {
  // Enabled if either implementation (C++ or Rust) is registered and enabled
  for (const auto file:
       {RuntimeFiles::OPENXR_32BIT_JSON,
        RuntimeFiles::OPENXR_32BIT_RUST_JSON}) {
    // A missing JSON is "not enabled"; the throwing overload would
    // terminate in this noexcept getter.
    std::error_code ec;
    const auto jsonPath = std::filesystem::canonical(
      RuntimeFiles::GetInstallationDirectory() / file, ec);
    if (ec) {
      continue;
    }
    if (IsOpenXRAPILayerEnabled(jsonPath, RRF_SUBKEY_WOW6432KEY)) {
      return true;
    }
  }
  return false;
}

OpenKneeboard::fire_and_forget VRSettingsPage::OpenXR64Enabled(
  bool enabled) noexcept {
  if (enabled == OpenXR64Enabled()) {
    co_return;
  }

  const auto newValue = enabled ? OpenXRMode::AllUsers : OpenXRMode::Disabled;
  co_await SetOpenXR64ModeWithHelperProcess(
    newValue, mKneeboard->GetAppSettings().mOpenXRLayer);
  mPropertyChangedEvent(*this, PropertyChangedEventArgs(L"OpenXR64Enabled"));
}

OpenKneeboard::fire_and_forget VRSettingsPage::OpenXR32Enabled(
  bool enabled) noexcept {
  if (enabled == OpenXR32Enabled()) {
    co_return;
  }

  const auto newValue = enabled ? OpenXRMode::AllUsers : OpenXRMode::Disabled;
  co_await SetOpenXR32ModeWithHelperProcess(
    newValue, mKneeboard->GetAppSettings().mOpenXRLayer);
  mPropertyChangedEvent(*this, PropertyChangedEventArgs(L"OpenXR32Enabled"));
}

bool VRSettingsPage::GazeInputFocus() const noexcept {
  return mKneeboard->GetVRSettings().mEnableGazeInputFocus;
}

OpenKneeboard::fire_and_forget VRSettingsPage::GazeInputFocus(
  bool enabled) noexcept {
  auto vrc = mKneeboard->GetVRSettings();
  vrc.mEnableGazeInputFocus = enabled;
  co_await mKneeboard->SetVRSettings(vrc);
}

}// namespace winrt::OpenKneeboardApp::implementation

// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "DisplaySettingsPage.xaml.h"
#include "DisplaySettingsPage.g.cpp"
// clang-format on

#include "Globals.h"

#include <OpenKneeboard/KneeboardState.hpp>

#include <cmath>

using namespace OpenKneeboard;
using namespace winrt::Microsoft::UI::Xaml::Data;

namespace winrt::OpenKneeboardApp::implementation {

DisplaySettingsPage::DisplaySettingsPage() {
  InitializeComponent();
  mKneeboard = gKneeboard.lock();

  AddEventListener(
    mKneeboard->evSettingsChangedEvent,
    [](auto self) {
      self->mPropertyChangedEvent(*self, PropertyChangedEventArgs(L""));
    } | bind_refs_front(this)
      | bind_winrt_context(mUIThread));
}

DisplaySettingsPage::~DisplaySettingsPage() {
  this->RemoveAllEventListeners();
}

OpenKneeboard::fire_and_forget DisplaySettingsPage::RestoreDefaults(
  Windows::Foundation::IInspectable,
  Windows::Foundation::IInspectable) noexcept {
  auto ui = mKneeboard->GetUISettings();
  ui.mTint = {};
  ui.mInGameUI = {};
  co_await mKneeboard->SetUISettings(ui);
  co_await mKneeboard->ResetTextSettings();
  mPropertyChangedEvent(*this, PropertyChangedEventArgs(L""));
}

bool DisplaySettingsPage::InGameHeader() const noexcept {
  return mKneeboard->GetUISettings().mInGameUI.mHeaderEnabled;
}

OpenKneeboard::fire_and_forget DisplaySettingsPage::InGameHeader(
  bool value) noexcept {
  auto s = mKneeboard->GetUISettings();
  s.mInGameUI.mHeaderEnabled = value;
  co_await mKneeboard->SetUISettings(s);
}

bool DisplaySettingsPage::InGameFooter() const noexcept {
  return mKneeboard->GetUISettings().mInGameUI.mFooterEnabled;
}

OpenKneeboard::fire_and_forget DisplaySettingsPage::InGameFooter(
  bool value) noexcept {
  auto s = mKneeboard->GetUISettings();
  s.mInGameUI.mFooterEnabled = value;
  co_await mKneeboard->SetUISettings(s);
}

bool DisplaySettingsPage::InGameFooterFrameCount() const noexcept {
  return mKneeboard->GetUISettings().mInGameUI.mFooterFrameCountEnabled;
}

OpenKneeboard::fire_and_forget DisplaySettingsPage::InGameFooterFrameCount(
  bool value) noexcept {
  auto s = mKneeboard->GetUISettings();
  if (value == s.mInGameUI.mFooterFrameCountEnabled) {
    co_return;
  }
  s.mInGameUI.mFooterFrameCountEnabled = value;
  co_await mKneeboard->SetUISettings(s);
}

float DisplaySettingsPage::TextPageFontSize() {
  return mKneeboard->GetTextSettings().mFontSize;
}

OpenKneeboard::fire_and_forget DisplaySettingsPage::TextPageFontSize(
  float value) {
  auto s = mKneeboard->GetTextSettings();
  s.mFontSize = value;
  co_await mKneeboard->SetTextSettings(s);
}

bool DisplaySettingsPage::TintEnabled() {
  return mKneeboard->GetUISettings().mTint.mEnabled;
}

OpenKneeboard::fire_and_forget DisplaySettingsPage::TintEnabled(bool value) {
  auto settings = mKneeboard->GetUISettings();
  if (settings.mTint.mEnabled == value) {
    co_return;
  }
  settings.mTint.mEnabled = value;
  co_await mKneeboard->SetUISettings(settings);
}

winrt::Windows::UI::Color DisplaySettingsPage::Tint() {
  auto tint = mKneeboard->GetUISettings().mTint;
  return {
    .A = 0xff,
    .R = static_cast<uint8_t>(std::lround(tint.mRed * 0xff)),
    .G = static_cast<uint8_t>(std::lround(tint.mGreen * 0xff)),
    .B = static_cast<uint8_t>(std::lround(tint.mBlue * 0xff)),
  };
}

OpenKneeboard::fire_and_forget DisplaySettingsPage::Tint(
  Windows::UI::Color value) {
  auto settings = mKneeboard->GetUISettings();
  const auto originalTint = settings.mTint;
  auto& tint = settings.mTint;
  tint.mRed = (1.0f * value.R) / 0xff;
  tint.mGreen = (1.0f * value.G) / 0xff;
  tint.mBlue = (1.0f * value.B) / 0xff;
  if (tint == originalTint) {
    co_return;
  }
  co_await mKneeboard->SetUISettings(settings);
}

float DisplaySettingsPage::TintBrightness() {
  return mKneeboard->GetUISettings().mTint.mBrightness * 100.0f;
}

OpenKneeboard::fire_and_forget DisplaySettingsPage::TintBrightness(
  float value) {
  auto settings = mKneeboard->GetUISettings();
  if (settings.mTint.mBrightness == value / 100.0f) {
    co_return;
  }
  settings.mTint.mBrightness = value / 100.0f;
  co_await mKneeboard->SetUISettings(settings);
}

}// namespace winrt::OpenKneeboardApp::implementation

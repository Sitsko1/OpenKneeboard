// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "TabUIData.h"
#include "TabUIData.g.cpp"
#include "BrowserTabUIData.g.cpp"
#include "DCSRadioLogTabUIData.g.cpp"
#include "WindowCaptureTabUIData.g.cpp"

#include "TabUIDataTemplateSelector.g.cpp"
// clang-format on

#include "Globals.h"

#include <OpenKneeboard/BrowserTab.hpp>
#include <OpenKneeboard/DCSRadioLogTab.hpp>
#include <OpenKneeboard/IHasDebugInformation.hpp>
#include <OpenKneeboard/ITab.hpp>
#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/PluginTab.hpp>
#include <OpenKneeboard/TabsList.hpp>
#include <OpenKneeboard/WindowCaptureTab.hpp>

#include <OpenKneeboard/dprint.hpp>

#include <ranges>
#include <utility>

using namespace OpenKneeboard;
using namespace winrt::Microsoft::UI::Xaml::Data;

namespace winrt::OpenKneeboardApp::implementation {

OpenKneeboardApp::TabUIData CreateTabUIData(const std::shared_ptr<ITab>& tab) {
  OpenKneeboardApp::TabUIData tabData {nullptr};
  if (std::dynamic_pointer_cast<BrowserTab>(tab)) {
    tabData = winrt::make<BrowserTabUIData>();
  } else if (std::dynamic_pointer_cast<DCSRadioLogTab>(tab)) {
    tabData = winrt::make<DCSRadioLogTabUIData>();
  } else if (std::dynamic_pointer_cast<WindowCaptureTab>(tab)) {
    tabData = winrt::make<WindowCaptureTabUIData>();
  } else {
    tabData = winrt::make<TabUIData>();
  }
  tabData.InstanceID(tab->GetRuntimeID().GetTemporaryValue());
  return tabData;
}

TabUIData::~TabUIData() { this->RemoveAllEventListeners(); }

hstring TabUIData::Title() const {
  const auto tab = mTab.lock();
  if (!tab) {
    return {};
  }
  return to_hstring(tab->GetTitle());
}

void TabUIData::Title(hstring title) {
  auto tab = mTab.lock();
  if (!tab) {
    return;
  }
  if (std::ranges::all_of(title, iswspace)) {
    // It would have nothing to show in lists; put the old one back
    this->EmitPropertyChangedEvent(L"Title");
    return;
  }
  tab->SetTitle(to_string(title));
}

bool TabUIData::HasDebugInformation() const {
  const auto tab = mTab.lock();
  return tab && std::dynamic_pointer_cast<IHasDebugInformation>(tab);
}

hstring TabUIData::DebugInformation() const {
  const auto tab = mTab.lock();
  if (!tab) {
    return {};
  }
  const auto hdi = std::dynamic_pointer_cast<IHasDebugInformation>(tab);
  if (!hdi) {
    return {};
  }
  return winrt::to_hstring(hdi->GetDebugInformation());
}

hstring TabUIData::Problem() const {
  const auto tab = std::dynamic_pointer_cast<PluginTab>(mTab.lock());
  if (tab && tab->IsPluginMissing()) {
    return to_hstring(
      _("Plugin not installed. Reinstall the plugin, or remove this tab."));
  }
  return {};
}

bool TabUIData::HasProblem() const { return !Problem().empty(); }

uint64_t TabUIData::InstanceID() const {
  const auto tab = mTab.lock();
  if (!tab) {
    return {};
  }
  return tab->GetRuntimeID().GetTemporaryValue();
}

void TabUIData::InstanceID(uint64_t value) {
  auto kneeboard = gKneeboard.lock();
  // Not locked: apps only change on this thread, and switching profile holds the
  // lock while it waits for this thread

  this->RemoveAllEventListeners();
  mTab = {};

  const auto tabs = kneeboard->GetTabsList()->GetTabs();
  const auto it = std::ranges::find_if(
    tabs, [value](const auto& tab) { return tab->GetRuntimeID() == value; });
  if (it == tabs.end()) {
    return;
  }

  const auto tab = *it;
  mTab = tab;

  AddEventListener(tab->evSettingsChangedEvent, [weakThis = get_weak()]() {
    auto strongThis = weakThis.get();
    if (!strongThis) {
      return;
    }
    strongThis->mPropertyChangedEvent(
      *strongThis, PropertyChangedEventArgs(L"Title"));
  });

  const auto hdi = std::dynamic_pointer_cast<IHasDebugInformation>(tab);
  if (!hdi) {
    return;
  }

  AddEventListener(
    hdi->evDebugInformationHasChanged, [weakThis = get_weak()]() {
      auto self = weakThis.get();
      if (!self) {
        return;
      }
      self->mPropertyChangedEvent(
        *self, PropertyChangedEventArgs(L"DebugInformation"));
    });
}

bool BrowserTabUIData::IsSimHubIntegrationEnabled() const {
  const auto tab = GetTab();
  if (!tab) {
    return {};
  }
  return tab->IsSimHubIntegrationEnabled();
}

OpenKneeboard::fire_and_forget BrowserTabUIData::IsSimHubIntegrationEnabled(
  bool value) {
  const auto tab = GetTab();
  if (!tab) {
    co_return;
  }
  co_await tab->SetSimHubIntegrationEnabled(value);
}

bool BrowserTabUIData::AreOpenKneeboardAPIsEnabled() const {
  const auto tab = GetTab();
  if (!tab) {
    return {};
  }
  return tab->AreOpenKneeboardAPIsEnabled();
}

OpenKneeboard::fire_and_forget BrowserTabUIData::AreOpenKneeboardAPIsEnabled(
  const bool value) {
  const auto tab = GetTab();
  if (!tab) {
    co_return;
  }
  if (value == tab->AreOpenKneeboardAPIsEnabled()) {
    co_return;
  }
  const auto weak = get_weak();
  co_await tab->SetOpenKneeboardAPIsEnabled(value);
  if (const auto self = weak.get(); self && self->mPropertyChangedEvent) {
    self->mPropertyChangedEvent(
      *self, PropertyChangedEventArgs(L"AreOpenKneeboardAPIsEnabled"));
  }
}

bool BrowserTabUIData::IsBackgroundTransparent() const {
  const auto tab = GetTab();
  if (!tab) {
    return {};
  }
  return tab->IsBackgroundTransparent();
}

OpenKneeboard::fire_and_forget BrowserTabUIData::IsBackgroundTransparent(
  bool value) {
  const auto tab = GetTab();
  if (!tab) {
    co_return;
  }
  co_await tab->SetBackgroundTransparent(value);
}

std::shared_ptr<BrowserTab> BrowserTabUIData::GetTab() const {
  auto tab = mTab.lock();
  if (!tab) {
    return {};
  }

  auto refined = std::dynamic_pointer_cast<BrowserTab>(tab);
  if (!refined) [[unlikely]] {
    fatal("Expected a BrowserTab but didn't get one");
  }
  return refined;
}

std::shared_ptr<DCSRadioLogTab> DCSRadioLogTabUIData::GetTab() const {
  auto tab = mTab.lock();
  if (!tab) {
    return {};
  }
  auto refined = std::dynamic_pointer_cast<DCSRadioLogTab>(tab);
  if (!refined) [[unlikely]] {
    fatal("Expected a DCSRadioLogTab but didn't get one");
  }
  return refined;
}

uint8_t DCSRadioLogTabUIData::MissionStartBehavior() const {
  auto tab = this->GetTab();
  return tab ? std::to_underlying(tab->GetMissionStartBehavior()) : 0;
}

void DCSRadioLogTabUIData::MissionStartBehavior(uint8_t value) {
  auto tab = this->GetTab();
  if (!tab) {
    return;
  }
  tab->SetMissionStartBehavior(
    static_cast<DCSRadioLogTab::MissionStartBehavior>(value));
}

bool DCSRadioLogTabUIData::TimestampsEnabled() const {
  const auto tab = GetTab();
  if (!tab) {
    return {};
  }
  return tab->GetTimestampsEnabled();
}

void DCSRadioLogTabUIData::TimestampsEnabled(bool value) {
  const auto tab = GetTab();
  if (!tab) {
    return;
  }
  tab->SetTimestampsEnabled(value);
}

winrt::hstring WindowCaptureTabUIData::WindowTitle() {
  const auto tab = GetTab();
  if (!tab) {
    return {};
  }
  return to_hstring(tab->GetMatchSpecification().mTitle);
}

OpenKneeboard::fire_and_forget WindowCaptureTabUIData::WindowTitle(
  const hstring& title) {
  const auto tab = GetTab();
  if (!tab) {
    co_return;
  }
  auto spec = tab->GetMatchSpecification();
  spec.mTitle = to_string(title);
  co_await tab->SetMatchSpecification(spec);
}

bool WindowCaptureTabUIData::MatchWindowClass() {
  const auto tab = GetTab();
  if (!tab) {
    return {};
  }
  return tab->GetMatchSpecification().mMatchWindowClass;
}

OpenKneeboard::fire_and_forget WindowCaptureTabUIData::MatchWindowClass(
  bool value) {
  const auto tab = GetTab();
  if (!tab) {
    co_return;
  }
  auto spec = tab->GetMatchSpecification();
  spec.mMatchWindowClass = value;
  co_await tab->SetMatchSpecification(spec);
}

uint8_t WindowCaptureTabUIData::MatchWindowTitle() {
  const auto tab = GetTab();
  if (!tab) {
    return {};
  }
  return static_cast<uint8_t>(tab->GetMatchSpecification().mMatchTitle);
}

OpenKneeboard::fire_and_forget WindowCaptureTabUIData::MatchWindowTitle(
  uint8_t value) {
  const auto tab = GetTab();
  if (!tab) {
    co_return;
  }
  auto spec = tab->GetMatchSpecification();
  spec.mMatchTitle =
    static_cast<WindowCaptureTab::MatchSpecification::TitleMatchKind>(value);
  co_await tab->SetMatchSpecification(spec);
}

bool WindowCaptureTabUIData::IsInputEnabled() const {
  const auto tab = GetTab();
  if (!tab) {
    return {};
  }
  return tab->IsInputEnabled();
}

void WindowCaptureTabUIData::IsInputEnabled(bool value) {
  const auto tab = GetTab();
  if (!tab) {
    return;
  }
  tab->SetIsInputEnabled(value);
}

bool WindowCaptureTabUIData::IsCursorCaptureEnabled() const {
  const auto tab = GetTab();
  if (!tab) {
    return {};
  }
  return tab->IsCursorCaptureEnabled();
}

OpenKneeboard::fire_and_forget WindowCaptureTabUIData::IsCursorCaptureEnabled(
  bool value) {
  const auto tab = GetTab();
  if (!tab) {
    co_return;
  }
  co_await tab->SetCursorCaptureEnabled(value);
}

bool WindowCaptureTabUIData::CaptureClientArea() const {
  const auto tab = GetTab();
  if (!tab) {
    return {};
  }
  return tab->GetCaptureArea() == HWNDPageSource::CaptureArea::ClientArea;
}

OpenKneeboard::fire_and_forget WindowCaptureTabUIData::CaptureClientArea(
  bool enabled) {
  const auto tab = GetTab();
  if (!tab) {
    co_return;
  }
  co_await tab->SetCaptureArea(
    enabled ? HWNDPageSource::CaptureArea::ClientArea
            : HWNDPageSource::CaptureArea::FullWindow);
}

hstring WindowCaptureTabUIData::ExecutablePathPattern() const {
  const auto tab = GetTab();
  if (!tab) {
    return {};
  }
  return to_hstring(tab->GetMatchSpecification().mExecutablePathPattern);
}

OpenKneeboard::fire_and_forget WindowCaptureTabUIData::ExecutablePathPattern(
  hstring pattern) {
  const auto tab = GetTab();
  if (!tab) {
    co_return;
  }
  auto spec = tab->GetMatchSpecification();
  spec.mExecutablePathPattern = to_string(pattern);
  co_await tab->SetMatchSpecification(spec);
}

hstring WindowCaptureTabUIData::WindowClass() const {
  const auto tab = GetTab();
  if (!tab) {
    return {};
  }
  return to_hstring(tab->GetMatchSpecification().mWindowClass);
}

OpenKneeboard::fire_and_forget WindowCaptureTabUIData::WindowClass(
  hstring value) {
  const auto tab = GetTab();
  if (!tab) {
    co_return;
  }
  auto spec = tab->GetMatchSpecification();
  spec.mWindowClass = to_string(value);
  co_await tab->SetMatchSpecification(spec);
}

std::shared_ptr<WindowCaptureTab> WindowCaptureTabUIData::GetTab() const {
  auto tab = mTab.lock();
  if (!tab) {
    return {};
  }
  auto refined = std::dynamic_pointer_cast<WindowCaptureTab>(tab);
  if (!refined) {
    dprint("Expected a WindowCaptureTab but didn't get one");
    OPENKNEEBOARD_BREAK;
  }
  return refined;
}

winrt::Microsoft::UI::Xaml::DataTemplate TabUIDataTemplateSelector::Generic() {
  return mGeneric;
}

void TabUIDataTemplateSelector::Generic(
  winrt::Microsoft::UI::Xaml::DataTemplate const& value) {
  mGeneric = value;
}

winrt::Microsoft::UI::Xaml::DataTemplate TabUIDataTemplateSelector::Browser() {
  return mBrowser;
}

void TabUIDataTemplateSelector::Browser(
  winrt::Microsoft::UI::Xaml::DataTemplate const& value) {
  mBrowser = value;
}

winrt::Microsoft::UI::Xaml::DataTemplate
TabUIDataTemplateSelector::DCSRadioLog() {
  return mDCSRadioLog;
}

void TabUIDataTemplateSelector::DCSRadioLog(
  winrt::Microsoft::UI::Xaml::DataTemplate const& value) {
  mDCSRadioLog = value;
}

winrt::Microsoft::UI::Xaml::DataTemplate
TabUIDataTemplateSelector::WindowCapture() {
  return mWindowCapture;
}

void TabUIDataTemplateSelector::WindowCapture(
  winrt::Microsoft::UI::Xaml::DataTemplate const& value) {
  mWindowCapture = value;
}

DataTemplate TabUIDataTemplateSelector::SelectTemplateCore(
  const IInspectable& item) {
  if (item.try_as<winrt::OpenKneeboardApp::BrowserTabUIData>()) {
    return mBrowser;
  }
  if (item.try_as<winrt::OpenKneeboardApp::DCSRadioLogTabUIData>()) {
    return mDCSRadioLog;
  }

  if (item.try_as<winrt::OpenKneeboardApp::WindowCaptureTabUIData>()) {
    return mWindowCapture;
  }

  return mGeneric;
}

DataTemplate TabUIDataTemplateSelector::SelectTemplateCore(
  const IInspectable& item,
  const DependencyObject&) {
  return this->SelectTemplateCore(item);
}

}// namespace winrt::OpenKneeboardApp::implementation

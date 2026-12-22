// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "TabsSettingsPage.xaml.h"
#include "TabsSettingsPage.g.cpp"

#include "TabUIData.g.cpp"
#include "BrowserTabUIData.g.cpp"
#include "DCSRadioLogTabUIData.g.cpp"
#include "WindowCaptureTabUIData.g.cpp"

#include "TabUIDataTemplateSelector.g.cpp"
// clang-format on

#include "AddAppMenu.h"
#include "Globals.h"
#include "PluginActions.h"

#include <OpenKneeboard/BrowserTab.hpp>
#include <OpenKneeboard/DCSRadioLogTab.hpp>
#include <OpenKneeboard/IHasDebugInformation.hpp>
#include <OpenKneeboard/ITab.hpp>
#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/PluginTab.hpp>
#include <OpenKneeboard/TabTypes.hpp>
#include <OpenKneeboard/TabView.hpp>
#include <OpenKneeboard/TabsList.hpp>

#include <OpenKneeboard/dprint.hpp>
#include <OpenKneeboard/inttypes.hpp>
#include <OpenKneeboard/scope_exit.hpp>

#include <winrt/Windows.ApplicationModel.DataTransfer.h>

#include <ranges>
#include <utility>

using namespace OpenKneeboard;
using namespace winrt::Microsoft::UI::Xaml::Controls;

namespace winrt::OpenKneeboardApp::implementation {

OpenKneeboardApp::TabUIData TabsSettingsPage::CreateTabUIData(
  const std::shared_ptr<ITab>& tab) {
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

TabsSettingsPage::TabsSettingsPage() {
  InitializeComponent();
  mKneeboard = gKneeboard.lock();

  AddEventListener(
    mKneeboard->GetTabsList()->evTabsChangedEvent,
    {
      get_weak(),
      [](auto self) {
        if (self->mUIIsChangingTabs) {
          return;
        }
        if (self->mPropertyChangedEvent) {
          self->mPropertyChangedEvent(*self, PropertyChangedEventArgs(L"Tabs"));
        }
      },
    });

  CreateAddTabMenu(AddTabTopButton(), FlyoutPlacementMode::Bottom);
  CreateAddTabMenu(AddTabBottomButton(), FlyoutPlacementMode::Top);
}

IVector<IInspectable> TabsSettingsPage::Tabs() noexcept {
  const std::shared_lock kbLock(*mKneeboard);

  auto tabs = winrt::single_threaded_observable_vector<IInspectable>();
  for (const auto& tab: mKneeboard->GetTabsList()->GetTabs()) {
    tabs.Append(CreateTabUIData(tab));
  }
  tabs.VectorChanged({this, &TabsSettingsPage::OnTabsChanged});
  return tabs;
}

TabsSettingsPage::~TabsSettingsPage() { this->RemoveAllEventListeners(); }

void TabsSettingsPage::CreateAddTabMenu(
  const Button& button,
  FlyoutPlacementMode placement) {
  MenuFlyout flyout;
  flyout.Placement(placement);
  FillAddAppMenu(
    flyout,
    [weak = get_weak()]() {
      const auto self = weak.get();
      return self ? self->XamlRoot() : nullptr;
    },
    mKneeboard,
    [weak = get_weak()](std::vector<std::shared_ptr<ITab>> tabs) {
      return AddTabs(weak.get(), std::move(tabs));
    });
  button.Flyout(flyout);
}

OpenKneeboard::fire_and_forget TabsSettingsPage::RestoreDefaults(
  IInspectable,
  RoutedEventArgs) noexcept {
  co_await RestoreDefaultApps(this->XamlRoot(), mKneeboard);
}

static std::shared_ptr<ITab> find_tab(const IInspectable& sender) {
  auto kneeboard = gKneeboard.lock();

  const auto tabID = ITab::RuntimeID::FromTemporaryValue(
    unbox_value<uint64_t>(sender.as<Button>().Tag()));
  auto tabsList = kneeboard->GetTabsList();
  const auto tabs = tabsList->GetTabs();
  auto it = std::ranges::find(tabs, tabID, &ITab::GetRuntimeID);
  if (it == tabs.end()) {
    return {nullptr};
  }
  return *it;
}

void TabsSettingsPage::CopyDebugInfo(
  const IInspectable& sender,
  const RoutedEventArgs&) {
  const auto text = unbox_value<hstring>(sender.as<FrameworkElement>().Tag());
  Windows::ApplicationModel::DataTransfer::DataPackage package;
  package.SetText(text);
  Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(package);
}

OpenKneeboard::fire_and_forget TabsSettingsPage::ShowDebugInfo(
  IInspectable sender,
  RoutedEventArgs) {
  const std::shared_lock lock(*mKneeboard);
  const auto tab = find_tab(sender);
  if (!tab) {
    co_return;
  }

  const auto debug = std::dynamic_pointer_cast<IHasDebugInformation>(tab);
  if (!debug) {
    co_return;
  }

  const auto info = debug->GetDebugInformation();
  if (info.empty()) {
    co_return;
  }

  DebugInfoText().Text(to_hstring(info));

  DebugInfoDialog().Title(
    winrt::box_value(
      to_hstring(std::format("'{}' - Debug Information", tab->GetTitle()))));
  CopyDebugInfoButton().Tag(winrt::box_value(to_hstring(info)));
  co_await DebugInfoDialog().ShowAsync();
}

OpenKneeboard::fire_and_forget TabsSettingsPage::ShowTabSettings(
  IInspectable sender,
  RoutedEventArgs) {
  const std::shared_lock lock(*mKneeboard);
  const auto tab = find_tab(sender);
  if (!tab) {
    co_return;
  }

  std::string title;

#define IT(label, kind) \
  if (std::dynamic_pointer_cast<kind##Tab>(tab)) { \
    title = label; \
  }
  OPENKNEEBOARD_TAB_TYPES
#undef IT
  if (title.empty()) {
    // We reach this for plugin tabs
    title = _("Tab Settings");
  } else {
    auto idx = title.find(" (");
    if (idx != std::string::npos) {
      title.erase(idx, std::string::npos);
    }
    title = std::format(_("{} Tab Settings"), title);
  }
  TabSettingsDialog().Title(box_value(to_hstring(title)));

  auto uiData = CreateTabUIData(tab);
  TabSettingsDialogContent().Content(uiData);
  TabSettingsDialogContent().ContentTemplateSelector(
    TabSettingsTemplateSelector());
  co_await TabSettingsDialog().ShowAsync();
  // Without this, crash if you:
  //
  // 1. Open tab settings
  // 2. Change a setting
  // 3. Switch profile
  // 4. Open tab settings for the same kind of tab
  //
  // Given that nulling out the content isn't enough, it seems like
  // there's unsafe caching in `ContentPresenter`: the template is fine
  // to re-use, but it shouldn't be re-using the old data
  TabSettingsDialogContent().Content({nullptr});
  TabSettingsDialogContent().ContentTemplateSelector({nullptr});
}

OpenKneeboard::fire_and_forget TabsSettingsPage::RemoveTab(
  IInspectable sender,
  RoutedEventArgs) {
  const auto tab = find_tab(sender);
  if (!tab) {
    co_return;
  }
  co_await RemoveApp(this->XamlRoot(), mKneeboard, tab);
}

task<void> TabsSettingsPage::AddTabs(
  winrt::com_ptr<TabsSettingsPage> self,
  std::vector<std::shared_ptr<ITab>> tabs) {
  if (!self) {
    co_return;
  }
  const std::shared_lock lock(*self->mKneeboard);

  self->mUIIsChangingTabs = true;
  const scope_exit changeComplete {
    [&]() { self->mUIIsChangingTabs = false; }};

  auto initialIndex = self->List().SelectedIndex();
  if (initialIndex == -1) {
    initialIndex = 0;
  }

  auto tabsList = self->mKneeboard->GetTabsList();

  auto idx = initialIndex;
  auto allTabs = tabsList->GetTabs();
  for (const auto& tab: tabs) {
    allTabs.insert(allTabs.begin() + idx++, tab);
  }
  co_await tabsList->SetTabs(allTabs);

  idx = initialIndex;
  auto items = self->List()
                 .ItemsSource()
                 .as<Windows::Foundation::Collections::IVector<IInspectable>>();
  for (const auto& tab: tabs) {
    items.InsertAt(idx++, CreateTabUIData(tab));
  }
}

OpenKneeboard::fire_and_forget TabsSettingsPage::OnTabsChanged(
  IInspectable,
  Windows::Foundation::Collections::IVectorChangedEventArgs) noexcept {
  const std::shared_lock lock(*mKneeboard);
  // For add/remove, the kneeboard state is updated first, but for reorder,
  // the ListView is the source of truth.
  //
  // Reorders are two-step: a remove and an insert
  auto items = List()
                 .ItemsSource()
                 .as<Windows::Foundation::Collections::IVector<IInspectable>>();
  auto tabsList = mKneeboard->GetTabsList();
  auto tabs = tabsList->GetTabs();
  if (items.Size() != tabs.size()) {
    // ignore the deletion ...
    co_return;
  }
  // ... but act on the insert :)
  mUIIsChangingTabs = true;
  const scope_exit changeComplete {[&]() { mUIIsChangingTabs = false; }};

  std::vector<std::shared_ptr<ITab>> reorderedTabs;
  for (auto item: items) {
    auto id =
      ITab::RuntimeID::FromTemporaryValue(item.as<TabUIData>()->InstanceID());
    auto it = std::ranges::find(tabs, id, &ITab::GetRuntimeID);
    if (it == tabs.end()) {
      continue;
    }
    reorderedTabs.push_back(*it);
  }
  co_await tabsList->SetTabs(reorderedTabs);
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
  const std::shared_lock lock(*kneeboard);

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
  return GetTab()->IsSimHubIntegrationEnabled();
}

OpenKneeboard::fire_and_forget BrowserTabUIData::IsSimHubIntegrationEnabled(
  bool value) {
  co_await GetTab()->SetSimHubIntegrationEnabled(value);
}

bool BrowserTabUIData::AreOpenKneeboardAPIsEnabled() const {
  return GetTab()->AreOpenKneeboardAPIsEnabled();
}

OpenKneeboard::fire_and_forget BrowserTabUIData::AreOpenKneeboardAPIsEnabled(
  const bool value) {
  if (value == GetTab()->AreOpenKneeboardAPIsEnabled()) {
    co_return;
  }
  const auto weak = get_weak();
  co_await GetTab()->SetOpenKneeboardAPIsEnabled(value);
  if (const auto self = weak.get(); self && self->mPropertyChangedEvent) {
    self->mPropertyChangedEvent(
      *self, PropertyChangedEventArgs(L"AreOpenKneeboardAPIsEnabled"));
  }
}

bool BrowserTabUIData::IsBackgroundTransparent() const {
  return GetTab()->IsBackgroundTransparent();
}

OpenKneeboard::fire_and_forget BrowserTabUIData::IsBackgroundTransparent(
  bool value) {
  co_await GetTab()->SetBackgroundTransparent(value);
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
  return this->GetTab()->GetTimestampsEnabled();
}

void DCSRadioLogTabUIData::TimestampsEnabled(bool value) {
  this->GetTab()->SetTimestampsEnabled(value);
}

winrt::hstring WindowCaptureTabUIData::WindowTitle() {
  return to_hstring(GetTab()->GetMatchSpecification().mTitle);
}

OpenKneeboard::fire_and_forget WindowCaptureTabUIData::WindowTitle(
  const hstring& title) {
  auto spec = GetTab()->GetMatchSpecification();
  spec.mTitle = to_string(title);
  co_await GetTab()->SetMatchSpecification(spec);
}

bool WindowCaptureTabUIData::MatchWindowClass() {
  return GetTab()->GetMatchSpecification().mMatchWindowClass;
}

OpenKneeboard::fire_and_forget WindowCaptureTabUIData::MatchWindowClass(
  bool value) {
  auto spec = GetTab()->GetMatchSpecification();
  spec.mMatchWindowClass = value;
  co_await GetTab()->SetMatchSpecification(spec);
}

uint8_t WindowCaptureTabUIData::MatchWindowTitle() {
  return static_cast<uint8_t>(GetTab()->GetMatchSpecification().mMatchTitle);
}

OpenKneeboard::fire_and_forget WindowCaptureTabUIData::MatchWindowTitle(
  uint8_t value) {
  auto spec = GetTab()->GetMatchSpecification();
  spec.mMatchTitle =
    static_cast<WindowCaptureTab::MatchSpecification::TitleMatchKind>(value);
  co_await GetTab()->SetMatchSpecification(spec);
}

bool WindowCaptureTabUIData::IsInputEnabled() const {
  return GetTab()->IsInputEnabled();
}

void WindowCaptureTabUIData::IsInputEnabled(bool value) {
  GetTab()->SetIsInputEnabled(value);
}

bool WindowCaptureTabUIData::IsCursorCaptureEnabled() const {
  return GetTab()->IsCursorCaptureEnabled();
}

OpenKneeboard::fire_and_forget WindowCaptureTabUIData::IsCursorCaptureEnabled(
  bool value) {
  co_await GetTab()->SetCursorCaptureEnabled(value);
}

bool WindowCaptureTabUIData::CaptureClientArea() const {
  return GetTab()->GetCaptureArea() == HWNDPageSource::CaptureArea::ClientArea;
}

OpenKneeboard::fire_and_forget WindowCaptureTabUIData::CaptureClientArea(
  bool enabled) {
  co_await GetTab()->SetCaptureArea(
    enabled ? HWNDPageSource::CaptureArea::ClientArea
            : HWNDPageSource::CaptureArea::FullWindow);
}

hstring WindowCaptureTabUIData::ExecutablePathPattern() const {
  return to_hstring(GetTab()->GetMatchSpecification().mExecutablePathPattern);
}

OpenKneeboard::fire_and_forget WindowCaptureTabUIData::ExecutablePathPattern(
  hstring pattern) {
  auto spec = GetTab()->GetMatchSpecification();
  spec.mExecutablePathPattern = to_string(pattern);
  co_await GetTab()->SetMatchSpecification(spec);
}

hstring WindowCaptureTabUIData::WindowClass() const {
  return to_hstring(GetTab()->GetMatchSpecification().mWindowClass);
}

OpenKneeboard::fire_and_forget WindowCaptureTabUIData::WindowClass(
  hstring value) {
  auto spec = GetTab()->GetMatchSpecification();
  spec.mWindowClass = to_string(value);
  co_await GetTab()->SetMatchSpecification(spec);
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

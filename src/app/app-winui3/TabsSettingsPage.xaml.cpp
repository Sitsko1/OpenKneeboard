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
// clang-format on

#include "AddAppMenu.h"
#include "Globals.h"
#include "PluginActions.h"
#include "TabUIData.h"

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

}// namespace winrt::OpenKneeboardApp::implementation

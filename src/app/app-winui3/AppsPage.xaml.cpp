// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "AppsPage.xaml.h"
#include "AppUIData.g.cpp"
#include "AppsPage.g.cpp"
// clang-format on

#include "AddAppMenu.h"
#include "AssignAppsPage.xaml.h"
#include "Globals.h"
#include "InstallPlugin.h"
#include "KneeboardControls.h"
#include "PluginActions.h"

#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/KneeboardText.hpp>
#include <OpenKneeboard/PluginRuntime.hpp>
#include <OpenKneeboard/PluginStore.hpp>
#include <OpenKneeboard/PluginTab.hpp>
#include <OpenKneeboard/TabTypes.hpp>
#include <OpenKneeboard/TabsList.hpp>

#include <OpenKneeboard/utf8.hpp>

#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>
#include <winrt/Windows.UI.Xaml.Interop.h>

#include <algorithm>
#include <format>
#include <ranges>

using namespace OpenKneeboard;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Windows::Foundation;

namespace winrt::OpenKneeboardApp::implementation {

namespace {

std::string GetTypeName(const std::shared_ptr<ITab>& tab) {
  std::string ret;
#define IT(label, kind) \
  if (std::dynamic_pointer_cast<kind##Tab>(tab)) { \
    ret = label; \
  }
  OPENKNEEBOARD_TAB_TYPES
#undef IT
  if (ret.empty()) {
    return _("Plugin");
  }
  // "Files (one per app)"
  if (const auto it = ret.find(" ("); it != std::string::npos) {
    ret.erase(it);
  }
  return ret;
}

std::shared_ptr<ITab> FindTab(KneeboardState* kneeboard, uint64_t instanceID) {
  const auto tabs = kneeboard->GetTabsList()->GetTabs();
  const auto it = std::ranges::find(
    tabs, ITab::RuntimeID::FromTemporaryValue(instanceID), &ITab::GetRuntimeID);
  return it == tabs.end() ? nullptr : *it;
}

/// At the end. The page may be gone by the time the user has picked a file.
task<void> AddApps(
  audited_ptr<KneeboardState> kneeboard,
  std::vector<std::shared_ptr<ITab>> apps) {
  auto tabs = kneeboard->GetTabsList()->GetTabs();
  tabs.append_range(apps);
  co_await kneeboard->GetTabsList()->SetTabs(tabs);
}

}// namespace

AppsPage::AppsPage() {
  InitializeComponent();
  mKneeboard = gKneeboard.lock();
  mItems = winrt::single_threaded_observable_vector<IInspectable>();
  List().ItemsSource(mItems);

  MenuFlyout flyout;
  flyout.Placement(Primitives::FlyoutPlacementMode::BottomEdgeAlignedRight);
  FillAddAppMenu(
    flyout,
    [weak = get_weak()]() {
      const auto self = weak.get();
      return self ? self->XamlRoot() : nullptr;
    },
    mKneeboard,
    [kneeboard = mKneeboard](std::vector<std::shared_ptr<ITab>> apps) {
      return AddApps(kneeboard, std::move(apps));
    });
  AddButton().Flyout(flyout);

  const auto refresh = [](auto self) { self->Refresh(); }
    | bind_refs_front(this) | bind_winrt_context(mUIThread);
  AddEventListener(mKneeboard->GetTabsList()->evTabsChangedEvent, refresh);
  // Kneeboards, names and plugin approvals
  AddEventListener(mKneeboard->evSettingsChangedEvent, refresh);
  AddEventListener(mKneeboard->GetPluginStore()->evTabTypesChanged, refresh);
  AddEventListener(mKneeboard->GetPluginRuntime()->evStatusChanged, refresh);
  Refresh();
}

AppsPage::~AppsPage() { this->RemoveAllEventListeners(); }

AppUIData::Data AppsPage::GetData(const std::shared_ptr<ITab>& tab) const {
  const auto kneeboard = mKneeboard.get();
  const auto available = kneeboard->GetTabsList()->GetTabs()
    | std::views::transform(&ITab::GetPersistentID) | std::ranges::to<Guids>();
  const auto path = GetAppPath(tab);

  auto type = GetTypeName(tab);
  if (!path.empty()) {
    type = std::format(_("{}: {}"), type, to_utf8(path.filename().wstring()));
  }

  const auto [problem, fix] = DescribeAppProblem(kneeboard, tab);
  return {
    .mInstanceID = tab->GetRuntimeID().GetTemporaryValue(),
    .mGlyph = to_hstring(GetAppGlyph(tab)),
    .mName = to_hstring(tab->GetTitle()),
    .mType = to_hstring(type),
    .mKneeboards = to_hstring(DescribeKneeboards(
      kneeboard->GetKneeboards(), tab->GetPersistentID(), available)),
    .mStatus = problem.empty()
      ? to_hstring(DescribePluginStatus(kneeboard, tab))
      : hstring {},
    .mProblem = to_hstring(problem),
    .mFixLabel = to_hstring(fix),
    .mAssignLabel = fix.empty() ? _(L"Assign to kneeboards") : L"",
  };
}

void AppsPage::Refresh() {
  // Replacing the rows would end the drag; it refreshes when it's done
  if (mIsDragging) {
    return;
  }

  std::vector<AppUIData::Data> rows;
  for (const auto& tab: mKneeboard->GetTabsList()->GetTabs()) {
    rows.push_back(this->GetData(tab));
  }

  AppUIData::UpdateRows(List(), mItems, rows);
  for (const UIElement& it: {
         UIElement {List()}, UIElement {HintText()}, UIElement {Buttons()}}) {
    it.Visibility(VisibleIf(!rows.empty()));
  }
  NoApps().Visibility(VisibleIf(rows.empty()));
}

void AppsPage::OnAddFirstClick(const IInspectable&, const IInspectable&) {
  AddButton().Flyout().ShowAt(AddFirstButton());
}

OpenKneeboard::fire_and_forget AppsPage::RestoreDefaults(
  IInspectable,
  IInspectable) {
  co_await RestoreDefaultApps(this->XamlRoot(), mKneeboard);
}

OpenKneeboard::fire_and_forget AppsPage::FixProblem(
  IInspectable sender,
  IInspectable) {
  const auto self = get_strong();
  const auto tab =
    FindTab(mKneeboard.get(), unbox_value<uint64_t>(sender.as<Button>().Tag()));
  if (!tab) {
    co_return;
  }
  co_await FixAppProblem(this->XamlRoot(), mKneeboard, tab);
  // It may have been fixed elsewhere, such as a file that's back
  this->Refresh();
}

void AppsPage::OnAssignClick(const IInspectable& sender, const IInspectable&) {
  if (
    const auto tab = FindTab(
      mKneeboard.get(), unbox_value<uint64_t>(sender.as<Button>().Tag()))) {
    AssignAppsPage::Open(Frame(), {.mApp = tab->GetPersistentID()});
  }
}

void AppsPage::OnItemClick(
  const IInspectable&,
  const ItemClickEventArgs& args) {
  const auto id =
    args.ClickedItem().as<OpenKneeboardApp::AppUIData>().InstanceID();
  if (FindTab(mKneeboard.get(), id)) {
    Frame().Navigate(xaml_typename<OpenKneeboardApp::AppPage>(), box_value(id));
  }
}

void AppsPage::OnDragStarting(const IInspectable&, const IInspectable&) {
  mIsDragging = true;
}

OpenKneeboard::fire_and_forget AppsPage::OnDragCompleted(
  IInspectable,
  IInspectable) {
  const auto self = get_strong();
  mIsDragging = false;

  const auto tabsList = mKneeboard->GetTabsList();
  std::vector<std::shared_ptr<ITab>> tabs;
  for (const auto& item: mItems) {
    if (
      auto tab = FindTab(
        mKneeboard.get(),
        item.as<OpenKneeboardApp::AppUIData>().InstanceID())) {
      tabs.push_back(std::move(tab));
    }
  }
  // Otherwise apps were added or removed during the drag
  if (std::ranges::is_permutation(tabs, tabsList->GetTabs())) {
    co_await tabsList->SetTabs(tabs);
  }
  this->Refresh();
}

OpenKneeboard::fire_and_forget AppsPage::OnListKeyDown(
  IInspectable,
  Input::KeyRoutedEventArgs args) {
  using winrt::Windows::System::VirtualKey;
  const auto up = args.Key() == VirtualKey::Up;
  if (
    !args.KeyStatus().IsMenuKeyDown
    || !(up || args.Key() == VirtualKey::Down)) {
    co_return;
  }
  args.Handled(true);

  const auto self = get_strong();
  const auto from = FindListRow(List(), args.OriginalSource());
  const auto to = from + (up ? -1 : 1);
  const auto tabsList = mKneeboard->GetTabsList();
  auto tabs = tabsList->GetTabs();
  if (from < 0 || to < 0 || to >= static_cast<int32_t>(tabs.size())) {
    co_return;
  }
  std::swap(tabs.at(from), tabs.at(to));
  co_await tabsList->SetTabs(tabs);
  AnnounceMove(TitleText(), tabs.at(to)->GetTitle(), to, tabs.size());

  this->Refresh();
  List().SelectedIndex(to);
  // The row that had the focus is gone
  List().ScrollIntoView(List().SelectedItem());
  List().UpdateLayout();
  if (const auto row = List().ContainerFromIndex(to).try_as<Control>()) {
    row.Focus(FocusState::Keyboard);
  }
}

void AppUIData::Update(const Data& data) {
  if (data == mData) {
    return;
  }
  mData = data;
  this->EmitPropertyChangedEvent(L"");
}

void AppUIData::UpdateRows(
  const ListView& list,
  const Collections::IObservableVector<IInspectable>& items,
  const std::vector<Data>& rows) {
  const auto getImpl = [](const IInspectable& item) {
    return get_self<AppUIData>(item.as<OpenKneeboardApp::AppUIData>());
  };
  const auto sameApps = std::ranges::equal(
    items,
    rows,
    {},
    [&](const auto& it) { return getImpl(it)->InstanceID(); },
    &AppUIData::Data::mInstanceID);
  if (sameApps) {
    // Keeps the selection, focus and scroll position
    for (uint32_t i = 0; i < rows.size(); ++i) {
      getImpl(items.GetAt(i))->Update(rows.at(i));
    }
    return;
  }

  const auto selected = list.SelectedItem();
  const auto selectedID = selected ? getImpl(selected)->InstanceID() : 0;
  std::vector<IInspectable> newItems;
  int32_t selectedIndex = -1;
  for (const auto& row: rows) {
    if (selected && row.mInstanceID == selectedID) {
      selectedIndex = static_cast<int32_t>(newItems.size());
    }
    auto item = winrt::make_self<AppUIData>();
    item->Update(row);
    newItems.push_back(*item);
  }
  items.ReplaceAll(newItems);
  list.SelectedIndex(selectedIndex);
}

hstring AppUIData::FixAccessibleName() const {
  return ActionName(mData.mFixLabel, mData.mName);
}

hstring AppUIData::ActionName(const hstring& action, const hstring& name) {
  return hstring {std::format(L"{}: {}", action, name)};
}

hstring AppUIData::ToString() const {
  std::wstring ret {mData.mName};
  for (const auto& it:
       {mData.mType, mData.mKneeboards, mData.mStatus, mData.mProblem}) {
    if (!it.empty()) {
      ret += L", ";
      ret += it;
    }
  }
  return hstring {ret};
}

Visibility AppUIData::VisibleIfText(const hstring& value) {
  return value.empty() ? Visibility::Collapsed : Visibility::Visible;
}

}// namespace winrt::OpenKneeboardApp::implementation

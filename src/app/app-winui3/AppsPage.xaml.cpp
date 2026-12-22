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
#include "Globals.h"
#include "InstallPlugin.h"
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

#include <algorithm>
#include <format>
#include <ranges>

using namespace OpenKneeboard;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;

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

/// For apps that show a file or folder
std::filesystem::path GetPath(const std::shared_ptr<ITab>& tab) {
  if (const auto it = std::dynamic_pointer_cast<SingleFileTab>(tab)) {
    return it->GetPath();
  }
  if (const auto it = std::dynamic_pointer_cast<FolderTab>(tab)) {
    return it->GetPath();
  }
  if (const auto it = std::dynamic_pointer_cast<EndlessNotebookTab>(tab)) {
    return it->GetPath();
  }
  return {};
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
  const auto path = GetPath(tab);

  auto type = GetTypeName(tab);
  if (!path.empty()) {
    type = std::format(_("{}: {}"), type, to_utf8(path.filename().wstring()));
  }

  // A file that can't be loaded has no icon of its own
  auto glyph = tab->GetGlyph();
  if (glyph.empty() && !path.empty()) {
    glyph = SingleFileTab::GetStaticGlyph();
  }

  std::string problem;
  std::string fix;
  switch (GetAppProblem(kneeboard, tab)) {
    case AppProblem::None:
      break;
    case AppProblem::FileMissing:
      problem =
        std::format(_("Can't find {}"), to_utf8(path.filename().wstring()));
      fix = _("Choose another file");
      break;
    case AppProblem::PluginMissing:
      problem = _("Its plugin isn't installed");
      fix = _("Install a plugin\u2026");
      break;
    case AppProblem::PluginTooNew:
      problem = _("Its plugin needs a newer version of OpenKneeboard");
      break;
    case AppProblem::NeedsApproval:
      problem = DescribePluginStatus(kneeboard, tab);
      fix = _("Approve\u2026");
      break;
  }

  return {
    .mInstanceID = tab->GetRuntimeID().GetTemporaryValue(),
    .mGlyph = to_hstring(glyph),
    .mName = to_hstring(tab->GetTitle()),
    .mType = to_hstring(type),
    .mKneeboards = to_hstring(DescribeKneeboards(
      kneeboard->GetKneeboards(), tab->GetPersistentID(), available)),
    .mStatus = problem.empty()
      ? to_hstring(DescribePluginStatus(kneeboard, tab))
      : hstring {},
    .mProblem = to_hstring(problem),
    .mFixLabel = to_hstring(fix),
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

  const auto getImpl = [](const IInspectable& item) {
    return get_self<AppUIData>(item.as<OpenKneeboardApp::AppUIData>());
  };
  const auto sameApps = std::ranges::equal(
    mItems,
    rows,
    {},
    [&](const auto& it) { return getImpl(it)->InstanceID(); },
    &AppUIData::Data::mInstanceID);
  if (sameApps) {
    // Keeps the selection, focus and scroll position
    for (uint32_t i = 0; i < rows.size(); ++i) {
      getImpl(mItems.GetAt(i))->Update(rows.at(i));
    }
    return;
  }

  const auto selected = List().SelectedItem();
  const auto selectedID = selected ? getImpl(selected)->InstanceID() : 0;
  std::vector<IInspectable> items;
  int32_t selectedIndex = -1;
  for (const auto& row: rows) {
    if (selected && row.mInstanceID == selectedID) {
      selectedIndex = static_cast<int32_t>(items.size());
    }
    auto item = winrt::make_self<AppUIData>();
    item->Update(row);
    items.push_back(*item);
  }
  mItems.ReplaceAll(items);
  List().SelectedIndex(selectedIndex);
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
  switch (GetAppProblem(mKneeboard.get(), tab)) {
    case AppProblem::FileMissing:
      co_await ChooseAnotherFile(mKneeboard, tab);
      break;
    case AppProblem::PluginMissing:
      co_await PickAndInstallPlugin(mKneeboard, this->XamlRoot());
      break;
    case AppProblem::NeedsApproval:
      if (const auto plugin = FindPlugin(mKneeboard.get(), *tab)) {
        co_await ApprovePluginPermissions(
          this->XamlRoot(), mKneeboard.get(), *plugin);
      }
      break;
    default:
      break;
  }
  // It may have been fixed elsewhere, such as a file that's back
  this->Refresh();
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
  const auto from = List().SelectedIndex();
  const auto to = from + (up ? -1 : 1);
  const auto tabsList = mKneeboard->GetTabsList();
  auto tabs = tabsList->GetTabs();
  if (from < 0 || to < 0 || to >= static_cast<int32_t>(tabs.size())) {
    co_return;
  }
  std::swap(tabs.at(from), tabs.at(to));
  co_await tabsList->SetTabs(tabs);

  this->Refresh();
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

hstring AppUIData::FixAccessibleName() const {
  return hstring {std::format(L"{}: {}", mData.mFixLabel, mData.mName)};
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

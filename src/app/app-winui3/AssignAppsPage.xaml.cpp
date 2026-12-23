// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "AssignAppsPage.xaml.h"
#include "AssignAppsPage.g.cpp"
// clang-format on

#include "AppsPage.xaml.h"
#include "Globals.h"
#include "KneeboardControls.h"
#include "KneeboardThumbnail.h"
#include "PluginActions.h"

#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/KneeboardText.hpp>
#include <OpenKneeboard/TabsList.hpp>

#include <OpenKneeboard/config.hpp>
#include <OpenKneeboard/scope_exit.hpp>
#include <OpenKneeboard/utf8.hpp>

#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.UI.Xaml.Interop.h>

#include <algorithm>
#include <chrono>
#include <format>
#include <ranges>

using namespace OpenKneeboard;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using winrt::Microsoft::UI::Xaml::Automation::AutomationProperties;
using winrt::Windows::ApplicationModel::DataTransfer::DataPackageOperation;

namespace winrt::OpenKneeboardApp::implementation {

namespace {

/// On both sides of the page
constexpr double PagePadding = 48;
constexpr double MinColumnWidth = 200;
constexpr double MaxColumnWidth = 420;
/// With more, they scroll sideways. A part of the next one shows that.
constexpr double MaxColumnsInView = 3;
constexpr double PartOfNextColumn = 0.25;
/// Below this, the buttons go below the title
constexpr double StackedWidth = 600;
// Below this there's no room for the lists, so the page scrolls instead
constexpr double MinPageHeight = 440;
constexpr winrt::Windows::Foundation::Size PictureSize {64, 42};

/// How close to the edge a drag scrolls the kneeboards, and how far
constexpr double ScrollEdge = 40;
constexpr double ScrollStep = 8;
constexpr std::chrono::milliseconds ScrollInterval {16};

}// namespace

AssignAppsPage::AssignAppsPage() {
  InitializeComponent();
  mKneeboard = gKneeboard.lock();
  mItems = winrt::single_threaded_observable_vector<IInspectable>();
  AppList().ItemsSource(mItems);

  // DragOver only comes when the pointer moves
  mScrollTimer.Interval(ScrollInterval);
  mScrollTimer.Tick([weak = get_weak()](const auto&, const auto&) {
    if (const auto self = weak.get()) {
      self->ScrollDuringDrag();
    }
  });
}

AssignAppsPage::~AssignAppsPage() { this->RemoveAllEventListeners(); }

bool AssignAppsPage::Open(
  const Controls::Frame& frame,
  const AssignAppsTarget& target) {
  return frame.Navigate(
    xaml_typename<OpenKneeboardApp::AssignAppsPage>(),
    box_value(to_hstring(target.ToString())));
}

void AssignAppsPage::OnNavigatedTo(
  const Navigation::NavigationEventArgs& args) {
  mTarget = AssignAppsTarget::Parse(
    to_string(unbox_value_or<hstring>(args.Parameter(), {})));
  mProfile = mKneeboard->GetProfileSettings().mActiveProfile;
  mUndo = KneeboardsUndo {mKneeboard->GetKneeboards()};

  const auto refresh = [](auto self) { self->Refresh(); }
    | bind_refs_front(this) | bind_winrt_context(mUIThread);
  AddEventListener(mKneeboard->evSettingsChangedEvent, refresh);
  AddEventListener(mKneeboard->GetTabsList()->evTabsChangedEvent, refresh);
  this->Refresh();
}

void AssignAppsPage::OnNavigatedFrom(const Navigation::NavigationEventArgs&) {
  this->RemoveAllEventListeners();
  mDrag.reset();
  mScrollTimer.Stop();
  mHasLeft = true;
}

bool AssignAppsPage::IsGone() const {
  return mKneeboard->GetProfileSettings().mActiveProfile != mProfile;
}

void AssignAppsPage::OnSizeChanged(
  const IInspectable&,
  const SizeChangedEventArgs&) {
  this->Arrange();
}

void AssignAppsPage::Arrange() {
  const auto width = this->ActualWidth() - PagePadding;
  if (width <= 0) {
    return;
  }
  Root().Height(std::max(this->ActualHeight(), MinPageHeight));
  // Not an AdaptiveTrigger: that's the width of the window
  const auto isStacked = width < StackedWidth;
  Grid::SetRow(Buttons(), isStacked ? 1 : 0);
  Grid::SetColumn(Buttons(), isStacked ? 0 : 1);

  const auto appsWidth = std::clamp(width * 0.24, 180.0, 320.0);
  AppsPanel().Width(appsWidth);
  const auto spacing = Columns().Spacing();
  const auto available = width - appsWidth - Body().ColumnSpacing();
  auto count = std::max(1.0, static_cast<double>(mColumns.size()));
  if (count > MaxColumnsInView) {
    count = MaxColumnsInView + PartOfNextColumn;
  }
  const auto columnWidth = std::clamp(
    (available - (spacing * (count - 1))) / count,
    MinColumnWidth,
    MaxColumnWidth);
  for (const auto& column: mColumns) {
    column.mRoot.Width(columnWidth);
  }
}

AssignAppsPage::Column AssignAppsPage::MakeColumn(const winrt::guid& id) {
  Column ret {
    .mID = id,
    .mRoot = Resources()
               .Lookup(box_value(L"KneeboardTemplate"))
               .as<DataTemplate>()
               .LoadContent()
               .as<Grid>(),
    .mItems = winrt::single_threaded_observable_vector<IInspectable>(),
  };
  ret.mList = ret.Find<ListView>(L"List");
  ret.mList.ItemsSource(ret.mItems);

  // A handler that holds its element would keep it alive forever
  const auto withColumn = [weak = get_weak(), id](auto f) {
    return [weak, id, f](const auto&, const auto& args) {
      const auto self = weak.get();
      if (!self || self->mHasLeft) {
        return;
      }
      if (const auto column = self->FindColumn(id)) {
        f(*self, *column, args);
      }
    };
  };
  ret.mRoot.DragOver(withColumn(
    [](AssignAppsPage& self, const Column& column, const auto& args) {
      self.OnAppDragOver(column, args);
    }));
  ret.mRoot.DragLeave(
    withColumn([](AssignAppsPage& self, const Column&, const auto&) {
      self.ShowDropTarget(nullptr);
    }));
  ret.mRoot.Drop(withColumn(
    [](AssignAppsPage& self, const Column& column, const auto& args) {
      self.OnAppDropped(column, args);
    }));
  ret.mList.DragItemsStarting(withColumn(
    [](AssignAppsPage& self, const Column& column, const auto& args) {
      self.BeginDrag(args, column.mID);
    }));
  ret.mList.DragItemsCompleted(
    withColumn([](AssignAppsPage& self, const Column&, const auto&) {
      self.OnDragCompleted(nullptr, nullptr);
    }));
  // Not KeyDown: the list handles the arrow keys
  ret.mList.PreviewKeyDown(
    withColumn([](AssignAppsPage& self, const Column&, const auto& args) {
      self.OnListKeyDown(args);
    }));
  ret.Find<Button>(L"AddButton")
    .Click(
      withColumn([](AssignAppsPage& self, const Column& column, const auto&) {
        if (const auto app = self.GetApp(self.AppList().SelectedItem())) {
          self.Place(
            app->GetPersistentID(), std::nullopt, column.mID, std::nullopt);
        }
      }));
  ret.Find<Button>(L"RenameButton")
    .Click(
      withColumn([](AssignAppsPage& self, const Column& column, const auto&) {
        self.Rename(column.mID, column.mName);
      }));
  ret.Find<Button>(L"ClearButton")
    .Click(
      withColumn([](AssignAppsPage& self, const Column& column, const auto&) {
        self.Clear(column.mID);
      }));
  ret.Find<ToggleSwitch>(L"CycleSwitch")
    .Toggled(withColumn([](
                          AssignAppsPage& self,
                          const Column& column,
                          const auto&) {
      if (self.mRefreshing) {
        return;
      }
      const auto on = column.Find<ToggleSwitch>(L"CycleSwitch").IsOn();
      const auto kneeboard = self.mKneeboard.get();
      self.Change(column.mID, [id = column.mID, on, kneeboard](Kneeboards& k) {
        if (FindView(k, id) && GetAppList(k.mApps, id).mCycleAllApps != on) {
          SetCycleAllApps(k, id, on, GetAvailableApps(kneeboard));
        }
      });
    }));
  return ret;
}

const AssignAppsPage::Column* AssignAppsPage::FindColumn(
  const winrt::guid& id) const {
  const auto it = std::ranges::find(mColumns, id, &Column::mID);
  return it == mColumns.end() ? nullptr : &*it;
}

std::optional<AssignAppsPage::Row> AssignAppsPage::FindRow(
  const IInspectable& element) const {
  for (auto it = element.try_as<DependencyObject>(); it;
       it = Media::VisualTreeHelper::GetParent(it)) {
    const auto item = it.try_as<ListViewItem>();
    if (!item) {
      continue;
    }
    for (const auto& column: mColumns) {
      if (
        const auto index = column.mList.IndexFromContainer(item); index >= 0) {
        return Row {column.mID, index};
      }
    }
    return std::nullopt;
  }
  return std::nullopt;
}

std::shared_ptr<ITab> AssignAppsPage::GetApp(const IInspectable& item) const {
  const auto data = item.try_as<OpenKneeboardApp::AppUIData>();
  if (!data) {
    return nullptr;
  }
  const auto tabs = mKneeboard->GetTabsList()->GetTabs();
  const auto it = std::ranges::find(
    tabs,
    ITab::RuntimeID::FromTemporaryValue(data.InstanceID()),
    &ITab::GetRuntimeID);
  return it == tabs.end() ? nullptr : *it;
}

std::shared_ptr<ITab> AssignAppsPage::GetApp(const Row& row) const {
  const auto column = this->FindColumn(row.mKneeboard);
  const auto index = static_cast<uint32_t>(row.mIndex);
  return (column && index < column->mItems.Size())
    ? this->GetApp(column->mItems.GetAt(index))
    : nullptr;
}

void AssignAppsPage::Refresh() {
  // Replacing the rows would end the drag; it refreshes when it's done
  if (mHasLeft || mDrag || mPendingChanges > 0 || this->IsGone()) {
    // If it's gone, the window is about to leave this page
    return;
  }
  auto k = mKneeboard->GetKneeboards();
  mUndo.Update(k);

  mRefreshing = true;
  const scope_exit done([this]() { mRefreshing = false; });

  std::vector<AppUIData::Data> rows;
  const auto available = GetAvailableApps(mKneeboard.get());
  // Cycling puts every app on a kneeboard, which would hide the ones that the
  // user hasn't placed yet
  auto placed = k;
  for (const auto& view: k.mViews.mViews) {
    SetCycleAllApps(placed, view.mGuid, false, {});
  }
  const auto shown = GetAppsOnKneeboards(placed, available);
  for (const auto& tab: mKneeboard->GetTabsList()->GetTabs()) {
    const auto id = tab->GetPersistentID();
    rows.push_back({
      .mInstanceID = tab->GetRuntimeID().GetTemporaryValue(),
      .mGlyph = to_hstring(GetAppGlyph(tab)),
      .mName = to_hstring(tab->GetTitle()),
      .mKneeboards = shown.contains(id)
        ? to_hstring(DescribeKneeboards(placed, id, available))
        : hstring {},
    });
  }
  AppUIData::UpdateRows(AppList(), mItems, rows);
  NoAppsText().Visibility(VisibleIf(rows.empty()));
  if (!mHasSelected) {
    mHasSelected = true;
    this->SelectFirstApp(k);
  }

  this->RefreshColumns(k);

  const auto canUndo = mUndo.CanUndo();
  const auto wasFocused = UndoButton().FocusState();
  UndoButton().IsEnabled(canUndo);
  if (!canUndo && wasFocused != FocusState::Unfocused) {
    DoneButton().Focus(wasFocused);
  }
}

void AssignAppsPage::SelectFirstApp(const Kneeboards& k) {
  const auto available = GetAvailableApps(mKneeboard.get());
  auto app = mTarget.mApp;
  if (!(app && std::ranges::contains(available, *app))) {
    app = FindAppOnNoKneeboard(k, available, available);
  }
  if (!available.empty()) {
    AppList().SelectedIndex(
      app ? static_cast<int32_t>(
              std::ranges::find(available, *app) - available.begin())
          : 0);
  }
}

void AssignAppsPage::RefreshColumns(Kneeboards& k) {
  const auto& views = k.mViews.mViews;
  NoKneeboards().Visibility(VisibleIf(views.empty()));
  Body().Visibility(VisibleIf(!views.empty()));

  // The rows that it's in can be replaced
  auto focus = std::exchange(mFocusNext, std::nullopt);
  std::vector<uint64_t> before;
  const auto getRows = [this](const winrt::guid& id) {
    std::vector<uint64_t> ret;
    if (const auto column = this->FindColumn(id)) {
      for (const auto& item: column->mItems) {
        ret.push_back(item.as<OpenKneeboardApp::AppUIData>().InstanceID());
      }
    }
    return ret;
  };
  const auto isChanging = focus.has_value();
  // There's none before the page is shown
  if (const auto root = this->XamlRoot(); root && !isChanging) {
    if (
      const auto row =
        this->FindRow(Input::FocusManager::GetFocusedElement(root))) {
      const auto app = this->GetApp(*row);
      focus = Focus {
        row->mKneeboard,
        app ? std::optional {app->GetPersistentID()} : std::nullopt,
        row->mIndex,
      };
      before = getRows(row->mKneeboard);
    }
  }

  const auto sameKneeboards =
    std::ranges::equal(mColumns, views, {}, &Column::mID, &ViewSettings::mGuid);
  if (!sameKneeboards) {
    std::vector<Column> columns;
    for (const auto& view: views) {
      const auto old = this->FindColumn(view.mGuid);
      columns.push_back(old ? *old : this->MakeColumn(view.mGuid));
    }
    mColumns = std::move(columns);
    Columns().Children().Clear();
    for (const auto& column: mColumns) {
      Columns().Children().Append(column.mRoot);
    }
    this->Arrange();
  }

  if (!sameKneeboards || views != mPictures) {
    mPictures = views;
    for (std::size_t i = 0; i < views.size(); ++i) {
      mColumns.at(i)
        .Find<Border>(L"Picture")
        .Child(CreateKneeboardThumbnail({views.at(i)}, views, PictureSize));
    }
  }
  for (std::size_t i = 0; i < views.size(); ++i) {
    auto& column = mColumns.at(i);
    column.mName = views.at(i).mName;
    this->RefreshColumn(column, k);
  }
  this->RefreshAddButtons();
  this->ShowDropTarget(nullptr);

  if (
    focus
    && (isChanging || !sameKneeboards || before != getRows(focus->mKneeboard))) {
    this->MoveFocus(*focus);
  }
}

void AssignAppsPage::RefreshColumn(const Column& column, const Kneeboards& k) {
  auto list = GetAppList(k.mApps, column.mID);
  const auto tabs = mKneeboard->GetTabsList()->GetTabs();
  const auto available = GetAvailableApps(mKneeboard.get());
  const auto count = ResolveKneeboardApps(list, available).size();
  const auto cycles = list.mCycleAllApps;
  list.mCycleAllApps = false;

  std::vector<AppUIData::Data> rows;
  for (const auto& id: ResolveKneeboardApps(list, available)) {
    const auto tab = *std::ranges::find(tabs, id, &ITab::GetPersistentID);
    rows.push_back({
      .mInstanceID = tab->GetRuntimeID().GetTemporaryValue(),
      .mGlyph = to_hstring(GetAppGlyph(tab)),
      .mName = to_hstring(tab->GetTitle()),
    });
  }
  AppUIData::UpdateRows(column.mList, column.mItems, rows);

  const auto name = column.Find<TextBlock>(L"NameText");
  name.Text(to_hstring(column.mName));
  // A long name doesn't fit
  ToolTipService::SetToolTip(name, box_value(name.Text()));
  column.Find<TextBlock>(L"CountText").Text(to_hstring(CountApps(count)));
  AutomationProperties::SetName(
    column.mList, to_hstring(std::format(_("Apps on {}"), column.mName)));
  column.Find<UIElement>(L"DropHint").Visibility(VisibleIf(rows.empty()));
  AutomationProperties::SetName(
    column.Find<Button>(L"RenameButton"),
    to_hstring(std::format(_("Rename {}"), column.mName)));
  const auto clear = column.Find<Button>(L"ClearButton");
  clear.Visibility(VisibleIf(!rows.empty()));
  const auto clearName =
    to_hstring(std::format(_("Clear all apps from {}"), column.mName));
  AutomationProperties::SetName(clear, clearName);
  ToolTipService::SetToolTip(clear, box_value(clearName));

  const auto others = column.Find<TextBlock>(L"OthersText");
  others.Text(
    rows.empty() ? _(L"This still shows every app. To empty it, turn off Cycle "
                     L"through all apps, then select Clear all.")
                 : _(L"and every other app"));
  others.Visibility(VisibleIf(cycles && count > rows.size()));

  const auto cycle = column.Find<ToggleSwitch>(L"CycleSwitch");
  cycle.IsOn(cycles);
  AutomationProperties::SetName(
    cycle,
    to_hstring(std::format(_("Cycle through all apps on {}"), column.mName)));
  column.Find<TextBlock>(L"CycleText")
    .Text(cycles ? _(L"On: every app") : _(L"Off: only these apps"));
}

void AssignAppsPage::RefreshAddButtons() {
  const auto selected = AppList().SelectedItem();
  const auto app = this->GetApp(selected);
  for (const auto& column: mColumns) {
    const auto id = app ? app->GetRuntimeID().GetTemporaryValue() : uint64_t {};
    const auto canAdd =
      app && std::ranges::none_of(column.mItems, [id](const auto& it) {
        return it.template as<OpenKneeboardApp::AppUIData>().InstanceID() == id;
      });
    const auto button = column.Find<Button>(L"AddButton");
    button.Visibility(VisibleIf(canAdd));
    if (canAdd) {
      const auto title = app->GetTitle();
      column.Find<TextBlock>(L"AddText")
        .Text(to_hstring(std::format(_("Add {}"), title)));
      const auto name =
        to_hstring(std::format(_("Add {} to {}"), title, column.mName));
      AutomationProperties::SetName(button, name);
      // A long name doesn't fit
      ToolTipService::SetToolTip(button, box_value(name));
    }
  }
}

void AssignAppsPage::MoveFocus(const Focus& focus) {
  const auto column = this->FindColumn(focus.mKneeboard);
  if (!column) {
    // Undoing 'Add kneeboard'
    (mColumns.empty() ? AddKneeboardButton() : DoneButton())
      .Focus(FocusState::Keyboard);
    return;
  }
  const auto count = static_cast<int32_t>(column->mItems.Size());
  if (count == 0) {
    const auto add = column->Find<Button>(L"AddButton");
    // Focusing something hidden throws
    if (add.Visibility() == Visibility::Visible) {
      if (add.Focus(FocusState::Keyboard)) {
        return;
      }
      if (!add.IsLoaded()) {
        // The column is new
        const auto token = std::make_shared<winrt::event_token>();
        *token = add.Loaded([token](const auto& sender, const auto&) {
          const auto button = sender.template as<Button>();
          button.Loaded(*token);
          if (button.Visibility() == Visibility::Visible) {
            button.Focus(FocusState::Keyboard);
          }
        });
        return;
      }
    } else if (
      focus.mIsNewKneeboard && !AppList().SelectedItem()
      && AppList().Focus(FocusState::Keyboard)) {
      // The next step is to choose an app
      return;
    }
    column->Find<ToggleSwitch>(L"CycleSwitch").Focus(FocusState::Keyboard);
    return;
  }
  auto index = std::clamp(focus.mIndex, 0, count - 1);
  for (int32_t i = 0; focus.mApp && i < count; ++i) {
    const auto app = this->GetApp(Row {column->mID, i});
    if (app && app->GetPersistentID() == *focus.mApp) {
      index = i;
    }
  }
  column->mList.ScrollIntoView(
    column->mItems.GetAt(static_cast<uint32_t>(index)));
  column->mList.UpdateLayout();
  if (
    const auto item =
      column->mList.ContainerFromIndex(index).try_as<Control>()) {
    item.Focus(FocusState::Keyboard);
  }
}

void AssignAppsPage::OnAppListLoaded(const IInspectable&, const IInspectable&) {
  const auto index = AppList().SelectedIndex();
  if (index >= 0) {
    AppList().ScrollIntoView(AppList().SelectedItem());
    AppList().UpdateLayout();
    if (
      const auto item = AppList().ContainerFromIndex(index).try_as<Control>()) {
      item.Focus(FocusState::Programmatic);
    }
  }
  if (!mTarget.mKneeboard) {
    return;
  }
  if (const auto column = this->FindColumn(*mTarget.mKneeboard)) {
    column->mRoot.StartBringIntoView();
  }
}

void AssignAppsPage::OnAppSelected(const IInspectable&, const IInspectable&) {
  if (!mRefreshing) {
    this->RefreshAddButtons();
  }
}

void AssignAppsPage::Enqueue(std::function<void(Kneeboards&)> change) {
  ++mPendingChanges;
  mKneeboard->ChangeKneeboards(mProfile, change, [weak = get_weak()]() {
    if (const auto self = weak.get()) {
      --self->mPendingChanges;
      self->Refresh();
    }
  });
}

void AssignAppsPage::Change(
  const winrt::guid& kneeboard,
  std::function<void(Kneeboards&)> change) {
  this->Enqueue([weak = get_weak(), kneeboard, change](Kneeboards& k) {
    const auto before = k;
    change(k);
    if (const auto self = weak.get()) {
      self->mUndo.Add(before, k, kneeboard);
    }
  });
}

void AssignAppsPage::Place(
  const winrt::guid& app,
  const std::optional<winrt::guid> from,
  const winrt::guid& to,
  const std::optional<winrt::guid> before) {
  this->Change(
    to, [=, weak = get_weak(), kneeboard = mKneeboard.get()](Kneeboards& k) {
      const auto old = k;
      if (
        !PlaceAppBefore(k, app, from, to, before, GetAvailableApps(kneeboard))
        || k == old) {
        return;
      }
      const auto self = weak.get();
      if (!self || self->mHasLeft) {
        return;
      }
      self->mFocusNext = Focus {.mKneeboard = to, .mApp = app};

      const auto tabs = kneeboard->GetTabsList()->GetTabs();
      const auto title =
        (*std::ranges::find(tabs, app, &ITab::GetPersistentID))->GetTitle();
      const auto name = FindView(k, to)->mName;
      const auto wasOn = from == to
        || std::ranges::contains(GetAppList(old.mApps, to).mApps, app);
      Announce(
        self->TitleText(),
        wasOn    ? std::format(_("{} moved on {}"), title, name)
          : from ? std::format(_("{} moved to {}"), title, name)
                 : std::format(_("{} added to {}"), title, name));
    });
}

void AssignAppsPage::OnListKeyDown(const Input::KeyRoutedEventArgs& args) {
  using winrt::Windows::System::VirtualKey;
  const auto key = args.Key();
  const auto isMove = args.KeyStatus().IsMenuKeyDown
    && (key == VirtualKey::Up || key == VirtualKey::Down);
  if (!(isMove || key == VirtualKey::Delete)) {
    return;
  }
  const auto row = this->FindRow(args.OriginalSource());
  if (!row) {
    return;
  }
  args.Handled(true);
  if (!isMove) {
    // Holding it must not remove them all
    if (!args.KeyStatus().WasKeyDown) {
      this->Remove(*row);
    }
    return;
  }
  const auto tab = this->GetApp(*row);
  if (!tab) {
    return;
  }
  this->Change(
    row->mKneeboard,
    [weak = get_weak(),
     kneeboard = mKneeboard.get(),
     id = row->mKneeboard,
     app = tab->GetPersistentID(),
     title = tab->GetTitle(),
     up = key == VirtualKey::Up](Kneeboards& k) {
      const auto available = GetAvailableApps(kneeboard);
      if (!(FindView(k, id) && StepApp(k, id, app, up, available))) {
        return;
      }
      const auto self = weak.get();
      if (!self || self->mHasLeft) {
        return;
      }
      self->mFocusNext = Focus {.mKneeboard = id, .mApp = app};
      auto list = GetAppList(k.mApps, id);
      list.mCycleAllApps = false;
      const auto shown = ResolveKneeboardApps(list, available);
      AnnounceMove(
        self->TitleText(),
        title,
        std::ranges::find(shown, app) - shown.begin(),
        shown.size());
    });
}

void AssignAppsPage::OnRemoveClick(
  const IInspectable& sender,
  const IInspectable&) {
  if (const auto row = this->FindRow(sender)) {
    this->Remove(*row);
  }
}

void AssignAppsPage::Remove(const Row& row) {
  const auto tab = this->GetApp(row);
  if (!tab) {
    return;
  }
  this->Change(
    row.mKneeboard,
    [weak = get_weak(),
     row,
     app = tab->GetPersistentID(),
     title = tab->GetTitle()](Kneeboards& k) {
      const auto view = FindView(k, row.mKneeboard);
      const auto old = k;
      if (view) {
        TakeAppOff(k, row.mKneeboard, app);
      }
      const auto self = weak.get();
      if (k == old || !self || self->mHasLeft) {
        return;
      }
      self->mFocusNext =
        Focus {.mKneeboard = row.mKneeboard, .mIndex = row.mIndex};
      Announce(
        self->TitleText(),
        GetAppList(k.mApps, row.mKneeboard).mCycleAllApps
          ? std::format(
              _("{} is still on {}, as one of every other app. Ctrl+Z puts it "
                "back in its place."),
              title,
              view->mName)
          : std::format(
              _("{} removed from {}. Ctrl+Z brings it back."),
              title,
              view->mName));
    });
}

void AssignAppsPage::Clear(const winrt::guid& kneeboard) {
  this->Change(kneeboard, [weak = get_weak(), kneeboard](Kneeboards& k) {
    const auto view = FindView(k, kneeboard);
    if (!view || GetAppList(k.mApps, kneeboard).mApps.empty()) {
      return;
    }
    TakeAllAppsOff(k, kneeboard);
    const auto self = weak.get();
    if (!self || self->mHasLeft) {
      return;
    }
    self->mFocusNext = Focus {.mKneeboard = kneeboard};
    Announce(
      self->TitleText(),
      GetAppList(k.mApps, kneeboard).mCycleAllApps
        ? std::format(
            _("List cleared. {} still cycles through every app. Ctrl+Z brings "
              "the list back."),
            view->mName)
        : std::format(
            _("All apps removed from {}. Ctrl+Z brings them back."),
            view->mName));
  });
}

OpenKneeboard::fire_and_forget AssignAppsPage::Rename(
  const winrt::guid kneeboard,
  const std::string oldName) {
  const auto self = get_strong();
  // The page can be gone by the time the dialog closes
  const auto xamlRoot = this->XamlRoot();
  const auto name =
    co_await AskKneeboardName(xamlRoot, oldName, /* isNew = */ false);
  if (name.empty()) {
    co_return;
  }
  if (mHasLeft || this->IsGone() || !this->FindColumn(kneeboard)) {
    co_await ShowSomethingChanged(xamlRoot, _("Nothing was renamed"));
    co_return;
  }
  this->Change(kneeboard, [kneeboard, name](Kneeboards& k) {
    if (const auto view = FindView(k, kneeboard)) {
      view->mName = name;
    }
  });
}

void AssignAppsPage::OnPageKeyDown(
  const IInspectable&,
  const Input::KeyRoutedEventArgs& args) {
  if (IsUndoKey(args)) {
    args.Handled(true);
    this->Undo();
  }
}

void AssignAppsPage::OnUndoClick(const IInspectable&, const IInspectable&) {
  this->Undo();
}

void AssignAppsPage::Undo() {
  if (mDrag) {
    return;
  }
  this->Enqueue([weak = get_weak()](Kneeboards& k) {
    const auto self = weak.get();
    if (!self || self->mHasLeft) {
      return;
    }
    const auto undone =
      self->mUndo.Undo(k, GetAvailableApps(self->mKneeboard.get()));
    if (!undone) {
      return;
    }
    if (!FindView(k, undone->mID)) {
      self->mFocusNext = Focus {.mKneeboard = undone->mID};
    }
    Announce(self->TitleText(), _("Undone"));
  });
}

OpenKneeboard::fire_and_forget AssignAppsPage::OnAddKneeboardClick(
  IInspectable,
  IInspectable) {
  const auto self = get_strong();
  // The page can be gone by the time the dialog closes
  const auto xamlRoot = this->XamlRoot();
  const auto name = co_await AskKneeboardName(
    xamlRoot,
    GetNewKneeboardName(mKneeboard->GetKneeboards().mViews),
    /* isNew = */ true);
  if (name.empty()) {
    co_return;
  }
  if (this->IsGone()) {
    co_await ShowSomethingChanged(xamlRoot, _("Nothing was added"));
    co_return;
  }
  this->Enqueue([weak = get_weak(), name](Kneeboards& k) {
    // A second click, before the button was gone
    if (!k.mViews.mViews.empty()) {
      return;
    }
    const auto before = k;
    const auto id = AddKneeboard(k, name);
    const auto self = weak.get();
    if (!(id && self) || self->mHasLeft) {
      return;
    }
    self->mUndo.Add(before, k, *id);
    self->mFocusNext = Focus {.mKneeboard = *id, .mIsNewKneeboard = true};
    Announce(
      self->TitleText(), std::format(_("{} added"), FindView(k, *id)->mName));
  });
}

void AssignAppsPage::OnDoneClick(const IInspectable&, const IInspectable&) {
  if (Frame().CanGoBack()) {
    Frame().GoBack();
  } else {
    Frame().Navigate(xaml_typename<OpenKneeboardApp::KneeboardsPage>());
  }
}

void AssignAppsPage::OnAppDragStarting(
  const IInspectable&,
  const DragItemsStartingEventArgs& args) {
  this->BeginDrag(args, std::nullopt);
}

void AssignAppsPage::BeginDrag(
  const DragItemsStartingEventArgs& args,
  const std::optional<winrt::guid> from) {
  const auto tab =
    args.Items().Size() == 1 ? this->GetApp(args.Items().GetAt(0)) : nullptr;
  if (!tab || mHasLeft) {
    args.Cancel(true);
    return;
  }
  mDrag = Drag {tab->GetPersistentID(), from};
  args.Data().RequestedOperation(
    from ? DataPackageOperation::Move : DataPackageOperation::Copy);
}

void AssignAppsPage::OnDragCompleted(const IInspectable&, const IInspectable&) {
  mDrag.reset();
  mScrollTimer.Stop();
  this->ShowDropTarget(nullptr);
  // Something else can have changed during the drag
  this->Refresh();
}

int32_t AssignAppsPage::GetDropIndex(const Column& column, const double y)
  const {
  const auto area = column.Find<Grid>(L"ListArea");
  const auto count = static_cast<int32_t>(column.mItems.Size());
  // ponytail: a drag doesn't scroll a long list. Dropping it above or below the
  // list puts it first or last.
  if (y < 0) {
    return 0;
  }
  if (y > area.ActualHeight()) {
    return count;
  }
  auto ret = count;
  for (int32_t i = 0; i < count; ++i) {
    // Rows that are scrolled away can have none
    const auto row =
      column.mList.ContainerFromIndex(i).try_as<FrameworkElement>();
    if (!row) {
      continue;
    }
    const auto top = row.TransformToVisual(area).TransformPoint({0, 0}).Y;
    if (y < top + (row.ActualHeight() / 2)) {
      return i;
    }
    ret = i + 1;
  }
  return ret;
}

void AssignAppsPage::OnAppDragOver(
  const Column& column,
  const DragEventArgs& args) {
  if (!mDrag || this->IsGone()) {
    return;
  }
  args.AcceptedOperation(
    mDrag->mFrom ? DataPackageOperation::Move : DataPackageOperation::Copy);
  const auto ui = args.DragUIOverride();
  ui.IsGlyphVisible(false);
  ui.IsCaptionVisible(true);
  ui.Caption(to_hstring(
    mDrag->mFrom ? std::format(_("Move to {}"), column.mName)
                 : std::format(_("Add to {}"), column.mName)));
  this->ShowDropTarget(
    &column,
    this->GetDropIndex(
      column, args.GetPosition(column.Find<Grid>(L"ListArea")).Y));
}

void AssignAppsPage::OnAppDropped(
  const Column& column,
  const DragEventArgs& args) {
  if (!mDrag || this->IsGone()) {
    return;
  }
  const auto index = this->GetDropIndex(
    column, args.GetPosition(column.Find<Grid>(L"ListArea")).Y);
  const auto before = this->GetApp(Row {column.mID, index});
  this->Place(
    mDrag->mApp,
    mDrag->mFrom,
    column.mID,
    before ? std::optional {before->GetPersistentID()} : std::nullopt);
}

void AssignAppsPage::ShowDropTarget(const Column* target, const int32_t index) {
  for (const auto& column: mColumns) {
    const auto isTarget = target && target->mID == column.mID;
    column.Find<Border>(L"Highlight")
      .Visibility(VisibleIf(
        isTarget || (!target && !mDrag && mTarget.mKneeboard == column.mID)));

    const auto mark = column.Find<Border>(L"DropMark");
    const auto count = static_cast<int32_t>(column.mItems.Size());
    const auto row = isTarget && count > 0
      ? column.mList.ContainerFromIndex(std::min(index, count - 1))
          .try_as<FrameworkElement>()
      : nullptr;
    if (!row) {
      mark.Visibility(Visibility::Collapsed);
      continue;
    }
    const auto area = column.Find<Grid>(L"ListArea");
    const auto y =
      row.TransformToVisual(area)
        .TransformPoint(
          {0, static_cast<float>(index < count ? 0 : row.ActualHeight())})
        .Y;
    mark.Margin(
      {8,
       std::clamp(
         y - (mark.Height() / 2),
         0.0,
         std::max(0.0, area.ActualHeight() - mark.Height())),
       8,
       0});
    mark.Visibility(Visibility::Visible);
  }
}

void AssignAppsPage::OnScrollerDragOver(
  const IInspectable&,
  const DragEventArgs& args) {
  if (!mDrag) {
    return;
  }
  const auto scroller = Scroller();
  mDragPosition = args.GetPosition(scroller);
  const auto x = mDragPosition.X;
  mScrollStep = x < ScrollEdge                ? -ScrollStep
    : x > scroller.ActualWidth() - ScrollEdge ? ScrollStep
                                              : 0;
  if (!this->CanScroll()) {
    mScrollTimer.Stop();
    return;
  }
  if (!mScrollTimer.IsEnabled()) {
    mScrollTimer.Start();
  }
  // Another kneeboard can be there by the time it's dropped, without another
  // DragOver: allow that, and don't name the one that's there now.
  args.AcceptedOperation(
    mDrag->mFrom ? DataPackageOperation::Move : DataPackageOperation::Copy);
  args.DragUIOverride().IsCaptionVisible(false);
}

void AssignAppsPage::OnScrollerDragLeave(
  const IInspectable&,
  const DragEventArgs&) {
  // Also when it leaves a kneeboard; the next DragOver starts it again
  mScrollTimer.Stop();
}

bool AssignAppsPage::CanScroll() {
  const auto scroller = Scroller();
  const auto offset = scroller.HorizontalOffset();
  return (mScrollStep < 0 && offset > 0)
    || (mScrollStep > 0 && offset < scroller.ScrollableWidth());
}

void AssignAppsPage::ScrollDuringDrag() {
  const auto scroller = Scroller();
  const auto it = std::ranges::find_if(mColumns, [&](const Column& column) {
    const auto [x, y] =
      scroller.TransformToVisual(column.mRoot).TransformPoint(mDragPosition);
    return x >= 0 && x < column.mRoot.ActualWidth() && y >= 0
      && y < column.mRoot.ActualHeight();
  });
  if (it == mColumns.end()) {
    this->ShowDropTarget(nullptr);
  } else {
    const auto y = scroller.TransformToVisual(it->Find<Grid>(L"ListArea"))
                     .TransformPoint(mDragPosition)
                     .Y;
    this->ShowDropTarget(&*it, this->GetDropIndex(*it, y));
  }

  if (this->CanScroll()) {
    scroller.ChangeView(
      scroller.HorizontalOffset() + mScrollStep, nullptr, nullptr, true);
  } else {
    mScrollTimer.Stop();
  }
}

}// namespace winrt::OpenKneeboardApp::implementation

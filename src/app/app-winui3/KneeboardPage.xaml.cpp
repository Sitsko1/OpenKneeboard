// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "KneeboardPage.xaml.h"
#include "KneeboardPage.g.cpp"
// clang-format on

#include "AppsPage.xaml.h"
#include "AssignAppsPage.xaml.h"
#include "Globals.h"
#include "KneeboardControls.h"
#include "KneeboardLayoutPage.xaml.h"
#include "KneeboardsPage.xaml.h"
#include "PluginActions.h"

#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/KneeboardText.hpp>
#include <OpenKneeboard/KneeboardView.hpp>
#include <OpenKneeboard/TabsList.hpp>
#include <OpenKneeboard/UserAction.hpp>

#include <OpenKneeboard/config.hpp>
#include <OpenKneeboard/scope_exit.hpp>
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

namespace winrt::OpenKneeboardApp::implementation {

namespace {

using MirrorType = ViewVRSettings::Type;

}// namespace

KneeboardPage::KneeboardPage() {
  InitializeComponent();
  mKneeboard = gKneeboard.lock();
  mItems = winrt::single_threaded_observable_vector<IInspectable>();
  List().ItemsSource(mItems);
  this->AddFields();
}

KneeboardPage::~KneeboardPage() { this->RemoveAllEventListeners(); }

void KneeboardPage::OnNavigatedTo(const Navigation::NavigationEventArgs& args) {
  mID = unbox_value<winrt::guid>(args.Parameter());
  mProfile = mKneeboard->GetProfileSettings().mActiveProfile;
  mUndo = KneeboardsUndo {mKneeboard->GetKneeboards()};

  const auto refresh = [](auto self) { self->Refresh(); }
    | bind_refs_front(this) | bind_winrt_context(mUIThread);
  AddEventListener(mKneeboard->evSettingsChangedEvent, refresh);
  AddEventListener(mKneeboard->GetTabsList()->evTabsChangedEvent, refresh);
  AddEventListener(
    mKneeboard->evUserActionEvent,
    [](auto self, const UserAction action) {
      if (action == UserAction::RECENTER_VR) {
        self->Refresh();
      }
    } | bind_refs_front(this)
      | bind_winrt_context(mUIThread));
  this->Refresh();
}

void KneeboardPage::OnNavigatedFrom(const Navigation::NavigationEventArgs&) {
  this->RemoveAllEventListeners();
  this->SaveEditedText();
  mHasLeft = true;
}

void KneeboardPage::SaveEditedText() { mFields.SaveEditedText(); }

void KneeboardPage::OnSizeChanged(
  const IInspectable&,
  const SizeChangedEventArgs& args) {
  // Not an AdaptiveTrigger: that's the width of the window
  VisualStateManager::GoToState(
    *this, args.NewSize().Width < 900 ? L"Stacked" : L"Wide", false);
  VisualStateManager::GoToState(
    *this,
    args.NewSize().Width < 500 ? L"TwoRowsOfButtons" : L"OneRowOfButtons",
    false);
}

void KneeboardPage::OnPositionSizeChanged(
  const IInspectable& sender,
  const SizeChangedEventArgs& args) {
  if (args.NewSize().Width == args.PreviousSize().Width) {
    return;
  }
  // Three columns, or two if that would cut off the text
  constexpr double MinFieldWidth = 122;
  const auto width = args.NewSize().Width;
  const auto grid = sender.as<Grid>();
  const auto third = (width - (2 * grid.ColumnSpacing())) / 3;
  ArrangeInColumns(grid, width, std::max(MinFieldWidth, third - 1));
}

bool KneeboardPage::IsGone() const {
  return mKneeboard->GetProfileSettings().mActiveProfile != mProfile
    || !std::ranges::contains(
           mKneeboard->GetViewsSettings().mViews, mID, &ViewSettings::mGuid);
}

void KneeboardPage::AddFields() {
  mFields = {
    [weak = get_weak()](auto change) {
      if (const auto self = weak.get(); self && !self->mHasLeft) {
        self->ChangeVR(change);
      }
    },
    [weak = get_weak()]() {
      if (const auto self = weak.get()) {
        self->RefreshSoon();
      }
    },
  };
  mFields.AddPosition(SideBox(), EyeLevelBox(), ForwardBox());
  mFields.AddRotation(TiltBox(), &VRPose::mRX);
  mFields.AddRotation(TurnBox(), &VRPose::mRY);
  mFields.AddRotation(RollBox(), &VRPose::mRZ);
  mFields.AddSize(MaxWidthBox(), MaxHeightBox());

  const auto addMultiplier =
    [this](const NumberBox& box, const float min, auto ref) {
      mFields.AddNumber(
        box,
        0.25,
        "\u00d7",
        2,
        [=](VRSettings it) { return ref(it); },
        [=](VRSettings& it, float value) {
          ref(it) = std::clamp(value, min, 4.0f);
        });
    };
  addMultiplier(
    ZoomBox(), 1, [](VRSettings& it) -> float& { return it.mZoomScale; });
  addMultiplier(LookWidthBox(), 0, [](VRSettings& it) -> float& {
    return it.mGazeTargetScale.mHorizontal;
  });
  addMultiplier(LookHeightBox(), 0, [](VRSettings& it) -> float& {
    return it.mGazeTargetScale.mVertical;
  });

  const auto addOpacity =
    [this](const NumberBox& box, float VROpacitySettings::* member) {
      mFields.AddNumber(
        box,
        5,
        "%",
        0,
        [=](const VRSettings& it) { return it.mOpacity.*member * 100; },
        [=](VRSettings& it, float value) {
          it.mOpacity.*member = std::clamp(value / 100, 0.0f, 1.0f);
        });
    };
  addOpacity(OpacityBox(), &VROpacitySettings::mNormal);
  addOpacity(LookOpacityBox(), &VROpacitySettings::mGaze);
}

void KneeboardPage::Enqueue(std::function<void(Kneeboards&)> change) {
  ++mPendingChanges;
  mKneeboard->ChangeKneeboards(
    mProfile,
    [id = mID, change](Kneeboards& k) {
      if (FindView(k, id)) {
        change(k);
      }
    },
    [weak = get_weak()]() {
      if (const auto self = weak.get()) {
        --self->mPendingChanges;
        self->Refresh();
      }
    });
}

void KneeboardPage::Change(std::function<void(Kneeboards&)> change) {
  this->Enqueue([weak = get_weak(), id = mID, change](Kneeboards& k) {
    const auto before = k;
    change(k);
    if (const auto self = weak.get()) {
      self->mUndo.Add(before, k, id);
    }
  });
}

void KneeboardPage::OnPageKeyDown(
  const IInspectable&,
  const Input::KeyRoutedEventArgs& args) {
  if (IsUndoKey(args)) {
    args.Handled(true);
    this->Undo();
  }
}

void KneeboardPage::OnUndoClick(const IInspectable&, const IInspectable&) {
  this->Undo();
}

void KneeboardPage::Undo() {
  if (mIsDragging) {
    return;
  }
  this->Enqueue([weak = get_weak()](Kneeboards& k) {
    const auto self = weak.get();
    if (!self || self->mHasLeft) {
      return;
    }
    if (self->mUndo.Undo(k, GetAvailableApps(self->mKneeboard.get()))) {
      Announce(self->TitleText(), _("Undone"));
    }
  });
}

void KneeboardPage::ChangeView(std::function<void(ViewSettings&)> change) {
  this->Change([id = mID, change](Kneeboards& k) { change(*FindView(k, id)); });
}

void KneeboardPage::ChangeVR(std::function<void(VRSettings&)> change) {
  this->ChangeView([change](ViewSettings& view) {
    // It may have become a mirror since
    if (view.mVR.GetType() == MirrorType::Independent) {
      auto settings = view.mVR.GetIndependentSettings();
      change(settings);
      view.mVR.SetIndependentSettings(settings);
    }
  });
}

void KneeboardPage::RefreshSoon() {
  this->DispatcherQueue().TryEnqueue([weak = get_weak()]() {
    if (const auto self = weak.get()) {
      self->Refresh();
    }
  });
}

void KneeboardPage::Refresh() {
  if (mHasLeft || mPendingChanges > 0 || this->IsGone()) {
    // If it's gone, the window is about to leave this page
    return;
  }
  auto k = mKneeboard->GetKneeboards();
  mUndo.Update(k);
  const auto& views = k.mViews.mViews;
  const auto& view = *FindView(k, mID);

  mRefreshing = true;
  const scope_exit done([this]() { mRefreshing = false; });

  TitleText().Text(to_hstring(view.mName));
  const auto tooMany = (&view - views.data()) >= MaxViewCount;
  if (tooMany) {
    TooManyBar().Message(to_hstring(
      std::format(
        _("This kneeboard can't show in VR: only the first {} can."),
        MaxViewCount)));
  }
  TooManyBar().IsOpen(tooMany);

  this->RefreshVR(view, views);
  this->RefreshApps(k);
  this->RefreshOpensWith(view);

  const auto canUndo = mUndo.CanUndo();
  const auto wasFocused = UndoButton().FocusState();
  UndoButton().IsEnabled(canUndo);
  if (!canUndo && wasFocused != FocusState::Unfocused) {
    AssignButton().Focus(wasFocused);
  }
}

void KneeboardPage::RefreshVR(
  const ViewSettings& view,
  const std::vector<ViewSettings>& views) {
  const auto type = view.mVR.GetType();
  const auto isMirror = type == MirrorType::HorizontalMirror;
  const auto isIndependent = type == MirrorType::Independent;
  const auto source = isMirror ? view.mVR.GetMirrorOfGUID() : winrt::guid {};
  const auto sourceView =
    std::ranges::find(views, source, &ViewSettings::mGuid);
  const auto sourceName = sourceView == views.end()
    ? std::string {_("a kneeboard that's gone")}
    : sourceView->mName;
  const auto settings = ResolveSettings(view, views);

  mFields.Show(settings, isIndependent);

  FollowsText().Text(to_hstring(std::format(_("Follows {}"), sourceName)));
  FollowsText().Visibility(VisibleIf(isMirror));
  RecenterText().Text(
    mKneeboard->HaveRecentered()
      ? _(L"Measured from where you last recentered.")
      : _(L"You haven't recentered since OpenKneeboard started."));

  ShowInVRSwitch().IsOn(view.mVR.mEnabled);
  ZoomSwitch().IsEnabled(isIndependent);
  LookAreaCombo().IsEnabled(isIndependent);
  ToolbarCombo().IsEnabled(isIndependent);
  if (settings) {
    ZoomSwitch().IsOn(settings->mEnableGazeZoom);
    ToolbarCombo().SelectedIndex(
      settings->mDisplayArea == ViewDisplayArea::Full ? 0 : 1);
    const auto [vertical, horizontal] = settings->mGazeTargetScale;
    constexpr auto custom = 3;
    const auto choice = vertical != horizontal ? custom
      : vertical == 0.5f                       ? 0
      : vertical == 1.0f                       ? 1
      : vertical == 2.0f                       ? 2
                                               : custom;
    mCustomLookArea = mCustomLookArea || choice == custom;
    LookAreaCombo().SelectedIndex(mCustomLookArea ? custom : choice);
  } else {
    ToolbarCombo().SelectedIndex(-1);
    LookAreaCombo().SelectedIndex(-1);
  }
  LookWidthBox().Visibility(VisibleIf(mCustomLookArea));
  LookHeightBox().Visibility(VisibleIf(mCustomLookArea));

  std::vector<KneeboardChoice> mirrors {{{}, _("Off")}};
  std::vector<std::string> followers;
  for (const auto& other: views) {
    if (other.mGuid == view.mGuid) {
      continue;
    }
    // A mirror of a mirror still works, but isn't offered
    if (
      other.mVR.GetType() == MirrorType::Independent
      || (isMirror && other.mGuid == source)) {
      mirrors.push_back(
        {other.mGuid, std::format(_("Opposite {}"), other.mName)});
    }
    if (
      other.mVR.GetType() == MirrorType::HorizontalMirror
      && other.mVR.GetMirrorOfGUID() == view.mGuid) {
      followers.push_back(other.mName);
    }
  }
  if (
    isMirror
    && !std::ranges::contains(mirrors, source, &KneeboardChoice::mID)) {
    mirrors.push_back({source, std::format(_("Opposite {}"), sourceName)});
  }
  const auto selected = isMirror ? std::optional {source}
    : isIndependent              ? std::optional {winrt::guid {}}
                                 : std::nullopt;
  ShowChoices(MirrorCombo(), mMirrorChoices, mirrors, selected);
  // It can still be turned off
  const auto isBlocked = !followers.empty() && !isMirror;
  MirrorCombo().IsEnabled(!isBlocked);
  MirrorText().Text(
    isBlocked ? to_hstring(
                  followers.size() == 1
                    ? std::format(
                        _("It can't mirror another one while {} follows it."),
                        followers.front())
                    : std::format(
                        _("It can't mirror another one while {} follow it."),
                        JoinNames(followers)))
              : hstring {_(
                  L"Mirror keeps it opposite another kneeboard, and turns off "
                  L"the settings they share.")});

  if (!isMirror) {
    mBeforeMirror.reset();
  }
  if (mBeforeMirror) {
    MirrorBar().Message(to_hstring(
      std::format(
        _("It's now opposite {}. That replaced its own position, size, zoom "
          "and opacity."),
        sourceName)));
  }
  MirrorBar().IsOpen(mBeforeMirror.has_value());
}

void KneeboardPage::RefreshApps(const Kneeboards& k) {
  auto list = GetAppList(k.mApps, mID);
  CycleSwitch().IsOn(list.mCycleAllApps);
  NoAppsText().Text(
    list.mCycleAllApps
      ? _(L"None first: it shows every app, in the order of the Apps page.")
      : _(L"No apps yet."));

  const auto views = mKneeboard->GetAllViewsInFixedOrder();
  const auto it =
    std::ranges::find(views, mID, &KneeboardView::GetPersistentGUID);
  const auto view = it == views.end() ? nullptr : *it;
  if (view != mView) {
    this->RemoveEventListener(mViewEvent);
    this->RemoveEventListener(mCurrentAppEvent);
    mViewEvent = {};
    mCurrentAppEvent = {};
    mView = view;
    if (view) {
      mViewEvent = AddEventListener(view->evTabsChangedEvent, [](auto self) {
        self->Refresh();
      } | bind_refs_front(this) | bind_winrt_context(mUIThread));
      mCurrentAppEvent = AddEventListener(
        view->evCurrentTabChangedEvent,
        [](auto self, const auto&) { self->Refresh(); } | bind_refs_front(this)
          | bind_winrt_context(mUIThread));
    }
  }

  // Replacing the rows would end the drag; it refreshes when it's done
  if (mIsDragging) {
    return;
  }

  // Swapping kneeboards can give it the other one's apps for a while
  const auto shown =
    view ? view->GetRootTabs() : std::vector<std::shared_ptr<ITab>> {};
  const auto current = view ? view->GetCurrentTab().lock() : nullptr;
  const auto tabs = mKneeboard->GetTabsList()->GetTabs();
  list.mCycleAllApps = false;
  std::vector<AppUIData::Data> rows;
  for (const auto& id: ResolveKneeboardApps(
         list,
         tabs | std::views::transform(&ITab::GetPersistentID)
           | std::ranges::to<Guids>())) {
    const auto tab = *std::ranges::find(tabs, id, &ITab::GetPersistentID);
    rows.push_back({
      .mInstanceID = tab->GetRuntimeID().GetTemporaryValue(),
      .mGlyph = to_hstring(GetAppGlyph(tab)),
      .mName = to_hstring(tab->GetTitle()),
      .mStatus = tab == current ? _(L"Showing now") : L"",
      .mCanShow = std::ranges::contains(shown, tab),
    });
  }
  AppUIData::UpdateRows(List(), mItems, rows);
  NoAppsText().Visibility(VisibleIf(rows.empty()));

  if (!mRowToFocus) {
    return;
  }
  const auto index = *mRowToFocus;
  mRowToFocus.reset();
  if (rows.empty()) {
    CycleSwitch().Focus(FocusState::Programmatic);
    return;
  }
  const auto row = std::min(
    static_cast<int32_t>(index), static_cast<int32_t>(rows.size()) - 1);
  List().SelectedIndex(row);
  List().ScrollIntoView(List().SelectedItem());
  List().UpdateLayout();
  if (const auto item = List().ContainerFromIndex(row).try_as<Control>()) {
    item.Focus(FocusState::Keyboard);
  }
}

void KneeboardPage::RefreshOpensWith(const ViewSettings& view) {
  std::vector<KneeboardChoice> choices {{{}, _("The first app")}};
  for (const auto& tab: mKneeboard->GetTabsForKneeboard(mID)) {
    choices.push_back({tab->GetPersistentID(), tab->GetTitle()});
  }
  const auto& selected = view.mDefaultTabID;
  if (!std::ranges::contains(choices, selected, &KneeboardChoice::mID)) {
    const auto tabs = mKneeboard->GetTabsList()->GetTabs();
    const auto it = std::ranges::find(tabs, selected, &ITab::GetPersistentID);
    choices.push_back({
      selected,
      it == tabs.end()
        ? std::string {_("An app that's gone")}
        : std::format(_("{} (not on this kneeboard)"), (*it)->GetTitle()),
    });
  }
  ShowChoices(OpensWithCombo(), mOpensWithChoices, choices, selected);
}

OpenKneeboard::fire_and_forget KneeboardPage::OnRenameClick(
  IInspectable,
  IInspectable) {
  const auto self = get_strong();
  // The page can be gone by the time the dialog closes
  const auto xamlRoot = this->XamlRoot();
  const auto name = co_await AskKneeboardName(
    xamlRoot, to_string(TitleText().Text()), /* isNew = */ false);
  if (name.empty()) {
    co_return;
  }
  if (this->IsGone()) {
    co_await ShowSomethingChanged(xamlRoot, _("Nothing was renamed"));
    co_return;
  }
  this->ChangeView([name](ViewSettings& view) { view.mName = name; });
}

void KneeboardPage::OnEditLayoutClick(
  const IInspectable&,
  const IInspectable&) {
  Frame().Navigate(
    xaml_typename<OpenKneeboardApp::KneeboardLayoutPage>(), box_value(mID));
}

void KneeboardPage::OnAssignAppsClick(
  const IInspectable&,
  const IInspectable&) {
  AssignAppsPage::Open(Frame(), {.mKneeboard = mID});
}

void KneeboardPage::OnWhileFlyingClick(
  const IInspectable&,
  const IInspectable&) {
  Frame().Navigate(
    xaml_typename<OpenKneeboardApp::KneeboardsPage>(),
    box_value(hstring {KneeboardsPage::ShowWhileFlying}));
}

void KneeboardPage::OnDeleteClick(const IInspectable&, const IInspectable&) {
  this->Change([id = mID, profile = mProfile](Kneeboards& k) {
    KneeboardsPage::OfferUndo(
      KneeboardsPage::DeletedKneeboard {
        .mBefore = k,
        .mID = id,
        .mName = FindView(k, id)->mName,
        .mProfile = profile,
      });
    DeleteKneeboard(k, id);
  });
}

std::shared_ptr<ITab> KneeboardPage::GetApp(const IInspectable& row) const {
  const auto button = row.try_as<Button>();
  const auto id = ITab::RuntimeID::FromTemporaryValue(
    button ? unbox_value<uint64_t>(button.Tag())
           : row.as<OpenKneeboardApp::AppUIData>().InstanceID());
  const auto tabs = mKneeboard->GetTabsList()->GetTabs();
  const auto it = std::ranges::find(tabs, id, &ITab::GetRuntimeID);
  return it == tabs.end() ? nullptr : *it;
}

void KneeboardPage::Reorder(Guids order) {
  this->Change([id = mID, order = std::move(order)](Kneeboards& k) {
    ReorderApps(k, id, order);
  });
}

void KneeboardPage::OnDragStarting(const IInspectable&, const IInspectable&) {
  mIsDragging = true;
}

void KneeboardPage::OnDragCompleted(const IInspectable&, const IInspectable&) {
  mIsDragging = false;
  Guids order;
  for (const auto& item: mItems) {
    if (const auto tab = this->GetApp(item)) {
      order.push_back(tab->GetPersistentID());
    }
  }
  this->Reorder(order);
}

void KneeboardPage::OnListKeyDown(
  const IInspectable&,
  const Input::KeyRoutedEventArgs& args) {
  using winrt::Windows::System::VirtualKey;
  const auto up = args.Key() == VirtualKey::Up;
  if (
    !args.KeyStatus().IsMenuKeyDown
    || !(up || args.Key() == VirtualKey::Down)) {
    return;
  }
  args.Handled(true);

  const auto from = FindListRow(List(), args.OriginalSource());
  const auto to = from + (up ? -1 : 1);
  if (from < 0 || to < 0 || to >= static_cast<int32_t>(mItems.Size())) {
    return;
  }
  Guids order;
  for (const auto& item: mItems) {
    const auto tab = this->GetApp(item);
    if (!tab) {
      return;
    }
    order.push_back(tab->GetPersistentID());
  }
  std::swap(order.at(from), order.at(to));
  mRowToFocus = to;
  const auto title = this->GetApp(mItems.GetAt(from))->GetTitle();
  AnnounceMove(TitleText(), title, to, order.size());
  this->Reorder(order);
}

void KneeboardPage::OnShowNowClick(
  const IInspectable& sender,
  const IInspectable&) {
  if (const auto tab = this->GetApp(sender)) {
    ShowOnKneeboard(mKneeboard.get(), mID, tab->GetRuntimeID());
    Announce(
      TitleText(),
      std::format(
        _("{} is showing on {}"),
        tab->GetTitle(),
        to_string(TitleText().Text())));
  }
}

void KneeboardPage::OnRemoveAppClick(
  const IInspectable& sender,
  const IInspectable&) {
  const auto tab = this->GetApp(sender);
  if (!tab) {
    return;
  }
  const auto instanceID = unbox_value<uint64_t>(sender.as<Button>().Tag());
  for (uint32_t i = 0; i < mItems.Size(); ++i) {
    const auto row = mItems.GetAt(i).as<OpenKneeboardApp::AppUIData>();
    if (row.InstanceID() == instanceID) {
      mRowToFocus = i;
    }
  }
  this->Change([weak = get_weak(),
                id = mID,
                app = tab->GetPersistentID(),
                title = tab->GetTitle()](Kneeboards& k) {
    TakeAppOff(k, id, app);
    if (const auto self = weak.get(); self && !self->mHasLeft) {
      Announce(
        self->TitleText(),
        std::format(
          _("{} removed from {}. Ctrl+Z brings it back."),
          title,
          FindView(k, id)->mName));
    }
  });
}

void KneeboardPage::OnCycleToggled(const IInspectable&, const IInspectable&) {
  if (mRefreshing) {
    return;
  }
  const auto available = GetAvailableApps(mKneeboard.get());
  this->Change([id = mID, on = CycleSwitch().IsOn(), available](Kneeboards& k) {
    if (GetAppList(k.mApps, id).mCycleAllApps != on) {
      SetCycleAllApps(k, id, on, available);
    }
  });
}

void KneeboardPage::OnRecenterClick(const IInspectable&, const IInspectable&) {
  mKneeboard->EnqueueOrderedEvent([kneeboard = mKneeboard.get()]() {
    return kneeboard->PostUserAction(UserAction::RECENTER_VR);
  });
}

void KneeboardPage::OnShowInVRToggled(
  const IInspectable&,
  const IInspectable&) {
  if (mRefreshing) {
    return;
  }
  this->ChangeView([on = ShowInVRSwitch().IsOn()](ViewSettings& view) {
    view.mVR.mEnabled = on;
  });
}

void KneeboardPage::OnZoomToggled(const IInspectable&, const IInspectable&) {
  if (mRefreshing) {
    return;
  }
  this->ChangeVR(
    [on = ZoomSwitch().IsOn()](VRSettings& vr) { vr.mEnableGazeZoom = on; });
}

void KneeboardPage::OnLookAreaChanged(
  const IInspectable&,
  const IInspectable&) {
  if (mRefreshing) {
    return;
  }
  constexpr float scales[] {0.5f, 1.0f, 2.0f};
  const auto index = LookAreaCombo().SelectedIndex();
  if (index < 0) {
    return;
  }
  mCustomLookArea = index >= std::ssize(scales);
  if (mCustomLookArea) {
    // The fields start with what it is now
    this->Refresh();
    return;
  }
  this->ChangeVR([scale = scales[index]](VRSettings& vr) {
    vr.mGazeTargetScale = {.mVertical = scale, .mHorizontal = scale};
  });
}

void KneeboardPage::OnToolbarChanged(const IInspectable&, const IInspectable&) {
  const auto index = ToolbarCombo().SelectedIndex();
  if (mRefreshing || index < 0) {
    return;
  }
  this->ChangeVR([index](VRSettings& vr) {
    vr.mDisplayArea =
      index == 0 ? ViewDisplayArea::Full : ViewDisplayArea::ContentOnly;
  });
}

void KneeboardPage::OnMirrorChanged(const IInspectable&, const IInspectable&) {
  const auto source = GetChoice(MirrorCombo(), mMirrorChoices);
  if (mRefreshing || !source) {
    return;
  }
  this->Change([weak = get_weak(), id = mID, source = *source](Kneeboards& k) {
    auto& vr = FindView(k, id)->mVR;
    if (source == winrt::guid {}) {
      if (vr.GetType() != MirrorType::Independent) {
        StopMirroring(k, id);
      }
      return;
    }
    // These may have changed since it was offered
    const auto other = FindView(k, source);
    const auto hasFollowers =
      std::ranges::any_of(k.mViews.mViews, [&](const ViewSettings& it) {
        return it.mVR.GetType() == MirrorType::HorizontalMirror
          && it.mVR.GetMirrorOfGUID() == id;
      });
    if (
      !other || other->mVR.GetType() != MirrorType::Independent
      || (hasFollowers && vr.GetType() != MirrorType::HorizontalMirror)) {
      return;
    }
    if (
      const auto self = weak.get();
      self && vr.GetType() == MirrorType::Independent) {
      self->mBeforeMirror = vr.GetIndependentSettings();
    }
    vr.SetHorizontalMirrorOf(source);
  });
}

void KneeboardPage::OnUndoMirrorClick(
  const IInspectable&,
  const IInspectable&) {
  if (!mBeforeMirror) {
    return;
  }
  // The button is about to go away
  MirrorCombo().Focus(FocusState::Programmatic);
  this->ChangeView([before = *mBeforeMirror](ViewSettings& view) {
    if (view.mVR.GetType() == MirrorType::HorizontalMirror) {
      view.mVR.SetIndependentSettings(before);
    }
  });
}

void KneeboardPage::OnMirrorBarClosed(
  const IInspectable&,
  const IInspectable&) {
  mBeforeMirror.reset();
}

void KneeboardPage::OnOpensWithChanged(
  const IInspectable&,
  const IInspectable&) {
  const auto app = GetChoice(OpensWithCombo(), mOpensWithChoices);
  if (mRefreshing || !app) {
    return;
  }
  this->ChangeView(
    [app = *app](ViewSettings& view) { view.mDefaultTabID = app; });
}

void KneeboardPage::OnDropDownClosed(const IInspectable&, const IInspectable&) {
  this->RefreshSoon();
}

}// namespace winrt::OpenKneeboardApp::implementation

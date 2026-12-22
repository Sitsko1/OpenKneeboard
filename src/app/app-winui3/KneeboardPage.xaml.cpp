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
#include "Globals.h"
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
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Windows.Globalization.NumberFormatting.h>
#include <winrt/Windows.UI.Xaml.Interop.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <ranges>

using namespace OpenKneeboard;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;

namespace winrt::OpenKneeboardApp::implementation {

namespace {

using MirrorType = ViewVRSettings::Type;

Visibility VisibleIf(bool value) {
  return value ? Visibility::Visible : Visibility::Collapsed;
}

struct NumberFormatter
  : winrt::implements<
      NumberFormatter,
      winrt::Windows::Globalization::NumberFormatting::INumberFormatter2,
      winrt::Windows::Globalization::NumberFormatting::INumberParser> {
  NumberFormatter(
    std::function<std::string(float)> format,
    std::function<std::optional<float>(std::string_view)> parse)
    : mFormat(std::move(format)),
      mParse(std::move(parse)) {}

  hstring FormatInt(int64_t value) {
    return this->FormatDouble(static_cast<double>(value));
  }
  hstring FormatUInt(uint64_t value) {
    return this->FormatDouble(static_cast<double>(value));
  }
  hstring FormatDouble(double value) {
    return to_hstring(mFormat(static_cast<float>(value)));
  }

  template <class T>
  Windows::Foundation::IReference<T> Parse(const hstring& text) {
    if (const auto value = mParse(to_string(text))) {
      return static_cast<T>(*value);
    }
    return nullptr;
  }
  auto ParseInt(const hstring& text) { return this->Parse<int64_t>(text); }
  auto ParseUInt(const hstring& text) { return this->Parse<uint64_t>(text); }
  auto ParseDouble(const hstring& text) { return this->Parse<double>(text); }

 private:
  std::function<std::string(float)> mFormat;
  std::function<std::optional<float>(std::string_view)> mParse;
};

TextBox FindTextBox(const DependencyObject& parent) {
  const auto count = Media::VisualTreeHelper::GetChildrenCount(parent);
  for (int32_t i = 0; i < count; ++i) {
    const auto child = Media::VisualTreeHelper::GetChild(parent, i);
    if (const auto box = child.try_as<TextBox>()) {
      return box;
    }
    if (const auto box = FindTextBox(child)) {
      return box;
    }
  }
  return nullptr;
}

/// Nothing unless the user is typing in it. `NumberBox::Text` only changes when
/// they're done. This doesn't check the focus: when leaving the page, that's
/// already elsewhere.
std::optional<std::string> GetUnsavedText(const NumberBox& numberBox) {
  const auto box = FindTextBox(numberBox);
  if (!box || box.Text() == numberBox.Text()) {
    return std::nullopt;
  }
  return to_string(box.Text());
}

ViewSettings* FindView(Kneeboards& k, const winrt::guid& id) {
  auto& views = k.mViews.mViews;
  const auto it = std::ranges::find(views, id, &ViewSettings::mGuid);
  return it == views.end() ? nullptr : &*it;
}

/// Leaves the box alone if it already shows this
template <class T>
void ShowChoices(
  const ComboBox& box,
  std::vector<T>& shown,
  const std::vector<T>& choices,
  const std::optional<winrt::guid>& selected) {
  // It's refreshed when it closes
  if (box.IsDropDownOpen()) {
    return;
  }
  if (choices != shown) {
    shown = choices;
    box.Items().Clear();
    for (const auto& choice: choices) {
      box.Items().Append(box_value(to_hstring(choice.mLabel)));
    }
  }
  const auto it =
    selected ? std::ranges::find(choices, *selected, &T::mID) : choices.end();
  box.SelectedIndex(
    it == choices.end() ? -1 : static_cast<int32_t>(it - choices.begin()));
}

template <class T>
std::optional<winrt::guid> GetChoice(
  const ComboBox& box,
  const std::vector<T>& shown) {
  const auto index = box.SelectedIndex();
  if (index < 0 || index >= std::ssize(shown)) {
    return std::nullopt;
  }
  return shown.at(index).mID;
}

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

void KneeboardPage::SaveEditedText() {
  for (const auto& field: mFields) {
    const auto text = GetUnsavedText(field.mBox);
    const auto value = text ? field.mParse(*text) : std::nullopt;
    if (value) {
      this->ChangeVR(
        [set = field.mSet, value = *value](auto& vr) { set(vr, value); });
    }
  }
}

void KneeboardPage::OnSizeChanged(
  const IInspectable&,
  const SizeChangedEventArgs& args) {
  // Not an AdaptiveTrigger: that's the width of the window
  VisualStateManager::GoToState(
    *this, args.NewSize().Width < 900 ? L"Stacked" : L"Wide", false);
}

bool KneeboardPage::IsGone() const {
  return mKneeboard->GetProfileSettings().mActiveProfile != mProfile
    || !std::ranges::contains(
           mKneeboard->GetViewsSettings().mViews, mID, &ViewSettings::mGuid);
}

void KneeboardPage::AddField(
  const NumberBox& box,
  const double step,
  decltype(Field::mFormat) format,
  decltype(Field::mParse) parse,
  decltype(Field::mGet) get,
  decltype(Field::mSet) set) {
  box.NumberFormatter(winrt::make<NumberFormatter>(format, parse));
  box.SmallChange(step);
  box.LargeChange(step * 5);
  box.ValueChanged([weak = get_weak(), set](auto&&, const auto& args) {
    const auto self = weak.get();
    if (!self || self->mRefreshing || self->mHasLeft) {
      return;
    }
    if (std::isnan(args.NewValue())) {
      // The user cleared it; show what it still is
      self->RefreshSoon();
      return;
    }
    self->ChangeVR([set, value = static_cast<float>(args.NewValue())](
                     auto& vr) { set(vr, value); });
  });
  // It isn't refreshed while the user types in it
  box.LostFocus([weak = get_weak()](auto&&, auto&&) {
    if (const auto self = weak.get()) {
      self->RefreshSoon();
    }
  });
  mFields.push_back({box, format, parse, get, set});
}

void KneeboardPage::AddFields() {
  const auto addOffset = [this](
                           const NumberBox& box,
                           const std::string_view negative,
                           const std::string_view positive,
                           auto get,
                           auto set) {
    this->AddField(
      box,
      0.01,
      [=](float it) { return FormatOffset(it, negative, positive); },
      [=](std::string_view it) { return ParseOffset(it, negative, positive); },
      get,
      set);
  };
  const auto addSize = [&](const NumberBox& box, auto member) {
    addOffset(
      box,
      {},
      {},
      [=](const VRSettings& it) { return it.mMaximumPhysicalSize.*member; },
      [=](VRSettings& it, float value) {
        // Nothing would show without a size
        it.mMaximumPhysicalSize.*member = std::max(value, 0.01f);
      });
  };
  const auto addNumber = [this](
                           const NumberBox& box,
                           const double step,
                           const std::string_view unit,
                           const int decimals,
                           auto get,
                           auto set) {
    this->AddField(
      box,
      step,
      [=](float it) { return FormatNumber(it, unit, decimals); },
      [=](std::string_view it) -> std::optional<float> {
        // The multiplication sign isn't on keyboards
        if (unit == "\u00d7" && (it.ends_with('x') || it.ends_with('X'))) {
          it.remove_suffix(1);
        }
        return ParseNumber(it, unit);
      },
      get,
      set);
  };
  const auto addRotation = [&](const NumberBox& box, float VRPose::* member) {
    addNumber(
      box,
      1,
      "\u00b0",
      1,
      [=](const VRSettings& it) { return RotationToDegrees(it.mPose.*member); },
      [=](VRSettings& it, float value) {
        it.mPose.*member = DegreesToRotation(value);
      });
  };
  const auto addMultiplier =
    [&](const NumberBox& box, const float min, auto ref) {
      addNumber(
        box,
        0.25,
        "\u00d7",
        2,
        [=](VRSettings it) { return ref(it); },
        [=](VRSettings& it, float value) {
          ref(it) = std::clamp(value, min, 4.0f);
        });
    };
  const auto addOpacity =
    [&](const NumberBox& box, float VROpacitySettings::* member) {
      addNumber(
        box,
        5,
        "%",
        0,
        [=](const VRSettings& it) { return it.mOpacity.*member * 100; },
        [=](VRSettings& it, float value) {
          it.mOpacity.*member = std::clamp(value / 100, 0.0f, 1.0f);
        });
    };

  addOffset(
    SideBox(),
    _("left"),
    _("right"),
    [](const VRSettings& it) { return it.mPose.mX; },
    [](VRSettings& it, float value) { it.mPose.mX = value; });
  addOffset(
    EyeLevelBox(),
    _("below"),
    _("above"),
    [](const VRSettings& it) { return it.mPose.mEyeY; },
    [](VRSettings& it, float value) { it.mPose.mEyeY = value; });
  // Forward is -Z in 3D
  addOffset(
    ForwardBox(),
    _("behind"),
    _("ahead"),
    [](const VRSettings& it) { return 0 - it.mPose.mZ; },
    [](VRSettings& it, float value) { it.mPose.mZ = 0 - value; });
  addRotation(TiltBox(), &VRPose::mRX);
  addRotation(TurnBox(), &VRPose::mRY);
  addRotation(RollBox(), &VRPose::mRZ);
  addSize(MaxWidthBox(), &Geometry2D::Size<float>::mWidth);
  addSize(MaxHeightBox(), &Geometry2D::Size<float>::mHeight);

  addMultiplier(
    ZoomBox(), 1, [](VRSettings& it) -> float& { return it.mZoomScale; });
  addMultiplier(LookWidthBox(), 0, [](VRSettings& it) -> float& {
    return it.mGazeTargetScale.mHorizontal;
  });
  addMultiplier(LookHeightBox(), 0, [](VRSettings& it) -> float& {
    return it.mGazeTargetScale.mVertical;
  });
  addOpacity(OpacityBox(), &VROpacitySettings::mNormal);
  addOpacity(LookOpacityBox(), &VROpacitySettings::mGaze);
}

void KneeboardPage::Change(std::function<void(Kneeboards&)> change) {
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

  for (const auto& field: mFields) {
    field.mBox.IsEnabled(isIndependent);
    if (GetUnsavedText(field.mBox)) {
      continue;
    }
    double value = std::numeric_limits<double>::quiet_NaN();
    if (settings) {
      // Rounded, as it's read back when the user leaves the field without
      // changing it. Values that are too large to read back stay as they are.
      const auto stored = field.mGet(*settings);
      value = field.mParse(field.mFormat(stored)).value_or(stored);
    }
    if (value != field.mBox.Value()) {
      field.mBox.Value(value);
    }
  }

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

  std::vector<Choice> mirrors {{{}, _("Off")}};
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
  if (isMirror && !std::ranges::contains(mirrors, source, &Choice::mID)) {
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
    mViewEvent = {};
    mView = view;
    if (view) {
      mViewEvent = AddEventListener(view->evTabsChangedEvent, [](auto self) {
        self->Refresh();
      } | bind_refs_front(this) | bind_winrt_context(mUIThread));
    }
  }

  // Replacing the rows would end the drag; it refreshes when it's done
  if (mIsDragging) {
    return;
  }

  // Swapping kneeboards can give it the other one's apps for a while
  const auto shown =
    view ? view->GetRootTabs() : std::vector<std::shared_ptr<ITab>> {};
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
  std::vector<Choice> choices {{{}, _("The first app")}};
  for (const auto& tab: mKneeboard->GetTabsForKneeboard(mID)) {
    choices.push_back({tab->GetPersistentID(), tab->GetTitle()});
  }
  const auto& selected = view.mDefaultTabID;
  if (!std::ranges::contains(choices, selected, &Choice::mID)) {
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
  OpenKneeboardApp::RenameTabDialog dialog;
  dialog.XamlRoot(xamlRoot);
  dialog.TabTitle(TitleText().Text());
  dialog.Prompt(_(L"What would you like to rename this kneeboard to?"));
  if (co_await dialog.ShowAsync() != ContentDialogResult::Primary) {
    co_return;
  }
  const auto name = to_string(dialog.TabTitle());
  if (name.empty()) {
    co_return;
  }
  if (this->IsGone()) {
    co_await ShowSomethingChanged(xamlRoot, _("Nothing was renamed"));
    co_return;
  }
  this->ChangeView([name](ViewSettings& view) { view.mName = name; });
}

void KneeboardPage::OnDeleteClick(const IInspectable&, const IInspectable&) {
  this->Change([id = mID, profile = mProfile](Kneeboards& k) {
    KneeboardsPage::OfferUndo({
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

  const auto from = List().SelectedIndex();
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
  this->Reorder(order);
}

void KneeboardPage::OnShowNowClick(
  const IInspectable& sender,
  const IInspectable&) {
  if (const auto tab = this->GetApp(sender)) {
    ShowOnKneeboard(mKneeboard.get(), mID, tab->GetRuntimeID());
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
  this->Change([id = mID, app = tab->GetPersistentID()](Kneeboards& k) {
    TakeAppOff(k, id, app);
  });
}

void KneeboardPage::OnCycleToggled(const IInspectable&, const IInspectable&) {
  if (mRefreshing) {
    return;
  }
  const auto available = mKneeboard->GetTabsList()->GetTabs()
    | std::views::transform(&ITab::GetPersistentID) | std::ranges::to<Guids>();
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

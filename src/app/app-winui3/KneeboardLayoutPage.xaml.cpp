// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "KneeboardLayoutPage.xaml.h"
#include "KneeboardLayoutPage.g.cpp"
// clang-format on

#include "AssignAppsPage.xaml.h"
#include "Globals.h"
#include "KneeboardPage.xaml.h"
#include "CockpitDrawing.h"
#include "KneeboardsPage.xaml.h"
#include "PluginActions.h"

#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/KneeboardText.hpp>
#include <OpenKneeboard/SHM.hpp>
#include <OpenKneeboard/TabsList.hpp>

#include <OpenKneeboard/config.hpp>
#include <OpenKneeboard/scope_exit.hpp>
#include <OpenKneeboard/utf8.hpp>

#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Interop.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <ranges>

using namespace OpenKneeboard;
using namespace OpenKneeboard::KneeboardLayout;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using winrt::Microsoft::UI::Xaml::Automation::AutomationProperties;
using winrt::Windows::System::VirtualKey;

namespace winrt::OpenKneeboardApp::implementation {

namespace {

using ViewType = ViewVRSettings::Type;

constexpr double MaxContentWidth = 1200;
constexpr double MinContentWidth = 280;
/// Below this, what's side by side goes below each other
constexpr double StackedWidth = 560;
constexpr double MinFieldWidth = 122;
constexpr double MinWrappedFieldWidth = 190;
/// The proportions that the seat view is designed for
constexpr double SeatShareOfWidth = 0.68;

/// So that a click doesn't move anything
constexpr float MinDrag = 3;
constexpr double GripSize = 12;
constexpr double GripTargetSize = 20;

std::optional<Step> GetStep(const VirtualKey key) {
  switch (key) {
    case VirtualKey::Left:
      return Step::Left;
    case VirtualKey::Right:
      return Step::Right;
    case VirtualKey::Up:
      return Step::Up;
    case VirtualKey::Down:
      return Step::Down;
    case VirtualKey::PageUp:
      return Step::Farther;
    case VirtualKey::PageDown:
      return Step::Nearer;
    default:
      return std::nullopt;
  }
}

// Unlike nothing, it takes the pointer
Media::Brush MakeTransparentBrush() {
  return Media::SolidColorBrush {winrt::Windows::UI::Color {}};
}

winrt::hstring DescribeSize(const Geometry2D::Size<float>& size) {
  return to_hstring(
    std::format(
      _("{} wide, {} high"),
      FormatOffset(size.mWidth),
      FormatOffset(size.mHeight)));
}

}// namespace

KneeboardLayoutPage::KneeboardLayoutPage() {
  InitializeComponent();
  mKneeboard = gKneeboard.lock();

  mFields = {
    [weak = get_weak()](auto change) {
      if (const auto self = weak.get(); self && !self->mHasLeft) {
        self->ChangeVR(self->mSelected, change);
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
  mFields.AddSize(MaxWidthBox(), MaxHeightBox());

  for (std::size_t i = 0; i < mCornerGrips.size(); ++i) {
    mCornerGrips.at(i) = this->MakeGrip(SeatCanvas(), Edit::Kind::Resize, i);
  }
  mTurnStem = {};
  mTurnStem.Style(GetAppStyle(L"SelectedKneeboardShapeStyle"));
  mTurnStem.StrokeThickness(1.5);
  mTurnStem.IsHitTestVisible(false);
  AboveCanvas().Children().Append(mTurnStem);
  mTurnGrip = this->MakeGrip(AboveCanvas(), Edit::Kind::Turn, 0);

  for (const auto& canvas: {SeatCanvas(), AboveCanvas()}) {
    // A handler that holds its canvas would keep it alive forever
    canvas.GettingFocus([weak = get_weak(), isSeat = canvas == SeatCanvas()](
                          auto&&, const Input::GettingFocusEventArgs& args) {
      if (const auto self = weak.get()) {
        self->OnTabInto(
          isSeat ? self->SeatCanvas() : self->AboveCanvas(), args);
      }
    });
    canvas.BringIntoViewRequested(
      [weak = get_weak()](auto&&, const BringIntoViewRequestedEventArgs& args) {
        // Pressing on a kneeboard gives it the focus; don't scroll it away from
        // the pointer
        const auto self = weak.get();
        if (self && self->mEdit && self->mEdit->mKind != Edit::Kind::Keys) {
          args.Handled(true);
        }
      });
  }
}

KneeboardLayoutPage::~KneeboardLayoutPage() { this->RemoveAllEventListeners(); }

void KneeboardLayoutPage::OnNavigatedTo(
  const Navigation::NavigationEventArgs& args) {
  mSelected = unbox_value_or<winrt::guid>(args.Parameter(), {});
  mProfile = mKneeboard->GetProfileSettings().mActiveProfile;
  mUndo = KneeboardsUndo {mKneeboard->GetKneeboards()};

  AddEventListener(
    mKneeboard->evSettingsChangedEvent,
    [](auto self) { self->Refresh(); } | bind_refs_front(this)
      | bind_winrt_context(mUIThread));
  this->Refresh();
}

void KneeboardLayoutPage::OnNavigatedFrom(
  const Navigation::NavigationEventArgs&) {
  this->RemoveAllEventListeners();
  this->SaveEditedText();
  mHasLeft = true;
}

void KneeboardLayoutPage::SaveEditedText() {
  this->InterruptEdit();
  mFields.SaveEditedText();
}

bool KneeboardLayoutPage::IsGone() const {
  return mKneeboard->GetProfileSettings().mActiveProfile != mProfile;
}

void KneeboardLayoutPage::OnSizeChanged(
  const IInspectable&,
  const SizeChangedEventArgs& args) {
  // Not an AdaptiveTrigger: that's the width of the window. 48 is the margins.
  const auto width =
    std::clamp(args.NewSize().Width - 48.0, MinContentWidth, MaxContentWidth);
  const auto isStacked = width < StackedWidth;
  Header().Width(width);
  Body().Width(width);

  const auto stackButtons = [&](const FrameworkElement& buttons) {
    Grid::SetRow(buttons, isStacked ? 1 : 0);
    Grid::SetColumn(buttons, isStacked ? 0 : 1);
  };
  stackButtons(Buttons());
  stackButtons(CardButtons());
  // Three buttons with icons are wider than the narrowest window
  CardButtons().Orientation(
    args.NewSize().Width < 440 ? Orientation::Vertical
                               : Orientation::Horizontal);

  Drawings().Orientation(
    isStacked ? Orientation::Vertical : Orientation::Horizontal);
  const auto available = isStacked ? width : width - Drawings().Spacing();
  const auto seatWidth = isStacked ? width : available * SeatShareOfWidth;
  const auto height = seatWidth * SeatCamera::HeightPerWidth;
  SeatColumn().Width(seatWidth);
  SeatFrame().Height(height);
  AboveFrame().Width(isStacked ? width : available - seatWidth);
  AboveFrame().Height(height);

  // Inside the card. All seven side by side, or four and three: not one alone.
  const auto fieldsWidth = width - 34;
  const auto fitsAll =
    fieldsWidth >= (7 * MinFieldWidth) + (6 * Fields().ColumnSpacing());
  ArrangeInColumns(
    Fields(), fieldsWidth, fitsAll ? MinFieldWidth : MinWrappedFieldWidth);
}

void KneeboardLayoutPage::OnCanvasSizeChanged(
  const IInspectable& sender,
  const SizeChangedEventArgs& args) {
  Media::RectangleGeometry clip;
  clip.Rect({0, 0, args.NewSize().Width, args.NewSize().Height});
  const auto canvas = sender.as<Canvas>();
  canvas.Clip(clip);
  if (canvas == SeatCanvas()) {
    DrawSeat(SeatBackdrop(), SeatCamera::ForWidth(args.NewSize().Width));
  }
  this->Redraw();
}

Canvas KneeboardLayoutPage::GetCanvas(const Edit::Kind kind) {
  return (kind == Edit::Kind::SeatDrag || kind == Edit::Kind::Resize)
    ? SeatCanvas()
    : AboveCanvas();
}

KneeboardLayoutPage::Shape& KneeboardLayoutPage::GetShape(
  Board& board,
  const Canvas& canvas) const {
  return canvas == board.mSeat.mControl.Parent() ? board.mSeat : board.mAbove;
}

KneeboardLayoutPage::Shape KneeboardLayoutPage::MakeShape(
  const winrt::guid& id,
  const Canvas& canvas) {
  Shape ret;
  ret.mTarget = {};
  ret.mTarget.Fill(MakeTransparentBrush());
  ret.mTarget.Stroke(MakeTransparentBrush());
  ret.mTarget.StrokeThickness(12);
  ret.mTarget.StrokeLineJoin(Media::PenLineJoin::Round);
  ret.mPolygon = {};
  const Canvas page;
  ret.mPage.emplace(page);
  ret.mName = {};
  ret.mLabel = {};
  ret.mLabel.Child(ret.mName);
  // It can be over other kneeboards
  ret.mLabel.IsHitTestVisible(canvas == SeatCanvas());
  Canvas content;
  content.Children().Append(ret.mTarget);
  content.Children().Append(ret.mPolygon);
  content.Children().Append(page);
  content.Children().Append(ret.mLabel);

  ret.mControl = {};
  const auto& control = ret.mControl;
  control.Content(content);
  control.IsTabStop(true);
  control.UseSystemFocusVisuals(true);
  // The page would scroll instead
  control.ManipulationMode(Input::ManipulationModes::None);
  AutomationProperties::SetLocalizedControlType(control, _(L"kneeboard"));

  control.GotFocus([weak = get_weak(), id](auto&&, auto&&) {
    if (const auto self = weak.get()) {
      self->Select(id);
    }
  });
  // The key can be released somewhere else
  control.LostFocus([weak = get_weak(), id](auto&&, auto&&) {
    const auto self = weak.get();
    if (
      self && self->mEdit && self->mEdit->mKind == Edit::Kind::Keys
      && self->mEdit->mID == id) {
      self->FinishEdit(true);
    }
  });
  const auto kind =
    canvas == SeatCanvas() ? Edit::Kind::SeatDrag : Edit::Kind::AboveDrag;
  control.KeyDown([weak = get_weak(), id, kind](auto&&, const auto& args) {
    if (const auto self = weak.get()) {
      self->OnKneeboardKeyDown(id, self->GetCanvas(kind), args);
    }
  });
  control.KeyUp([weak = get_weak()](auto&&, const auto& args) {
    const auto self = weak.get();
    if (
      self && self->mEdit && self->mEdit->mKeys.erase(args.Key()) > 0
      && self->mEdit->mKeys.empty()) {
      args.Handled(true);
      self->FinishEdit(true);
    }
  });
  this->AddPointerEvents(control, [id]() { return id; }, kind, 0);
  canvas.Children().Append(control);
  return ret;
}

Grid KneeboardLayoutPage::MakeGrip(
  const Canvas& canvas,
  const Edit::Kind kind,
  const std::size_t corner) {
  Shapes::Ellipse circle;
  circle.Style(
    Resources()
      .Lookup(box_value(L"GripStyle"))
      .as<winrt::Microsoft::UI::Xaml::Style>());
  circle.Width(GripSize);
  circle.Height(GripSize);
  Grid grip;
  grip.Width(GripTargetSize);
  grip.Height(GripTargetSize);
  grip.Background(MakeTransparentBrush());
  grip.ManipulationMode(Input::ManipulationModes::None);
  grip.Children().Append(circle);
  Canvas::SetZIndex(grip, 2);
  this->AddPointerEvents(
    grip,
    [weak = get_weak()]() {
      const auto self = weak.get();
      return self ? self->mSelected : winrt::guid {};
    },
    kind,
    corner);
  canvas.Children().Append(grip);
  return grip;
}

void KneeboardLayoutPage::AddPointerEvents(
  const UIElement& element,
  std::function<winrt::guid()> getID,
  const Edit::Kind kind,
  const std::size_t corner) {
  // In the window: saving what was typed can move the drawing, and the page
  // then scrolls it back some time after the press
  const auto getPoint = [](const Input::PointerRoutedEventArgs& args) {
    const auto position = args.GetCurrentPoint(nullptr).Position();
    return Point {position.X, position.Y};
  };

  element.PointerPressed(
    [=, weak = get_weak()](
      const IInspectable& sender, const Input::PointerRoutedEventArgs& args) {
      const auto self = weak.get();
      if (
        !self
        || !args.GetCurrentPoint(nullptr).Properties().IsLeftButtonPressed()) {
        return;
      }
      args.Handled(true);
      const auto id = getID();
      self->Select(id);
      const auto element = sender.as<UIElement>();
      if (
        self->BeginEdit({
          .mKind = kind,
          .mID = id,
          .mElement = element,
          .mFrom = getPoint(args),
          .mCorner = corner,
        })) {
        // Saving what was typed can take it out of the view, and capturing the
        // pointer for something hidden throws
        if (!(element.Visibility() == Visibility::Visible
              && element.CapturePointer(args.Pointer()))) {
          self->FinishEdit(false);
        }
      }
      // After the edit begins, so that this doesn't scroll
      self->FocusSelected(self->GetCanvas(kind));
    });
  const auto isDragging = [](const auto& self, const IInspectable& sender) {
    return self && self->mEdit && self->mEdit->mElement
      && self->mEdit->mElement == sender;
  };
  element.PointerMoved(
    [=, weak = get_weak()](
      const IInspectable& sender, const Input::PointerRoutedEventArgs& args) {
      if (const auto self = weak.get(); isDragging(self, sender)) {
        args.Handled(true);
        self->MoveEdit(getPoint(args));
      }
    });
  element.PointerWheelChanged(
    [=, weak = get_weak()](
      const IInspectable& sender, const Input::PointerRoutedEventArgs& args) {
      if (isDragging(weak.get(), sender)) {
        // Don't scroll it away from the pointer
        args.Handled(true);
      }
    });
  element.PointerReleased(
    [=, weak = get_weak()](
      const IInspectable& sender, const Input::PointerRoutedEventArgs& args) {
      if (const auto self = weak.get(); isDragging(self, sender)) {
        args.Handled(true);
        self->MoveEdit(getPoint(args));
        self->FinishEdit(true);
      }
    });
  const auto cancel = [=, weak = get_weak()](
                        const IInspectable& sender,
                        const Input::PointerRoutedEventArgs&) {
    if (const auto self = weak.get(); isDragging(self, sender)) {
      self->FinishEdit(false);
    }
  };
  element.PointerCanceled(cancel);
  element.PointerCaptureLost(cancel);
}

bool KneeboardLayoutPage::BeginEdit(Edit edit) {
  // Another finger, or a key that's held
  this->InterruptEdit();
  mFields.SaveEditedText();
  mFields.DiscardEditedText();

  const auto view = FindView(mShown, edit.mID);
  if (!view || view->mVR.GetType() != ViewType::Independent) {
    return false;
  }
  edit.mStart = view->mVR.GetIndependentSettings();
  mEdit = std::move(edit);
  return true;
}

void KneeboardLayoutPage::MoveEdit(const Point to) {
  const Point delta {to.mX - mEdit->mFrom.mX, to.mY - mEdit->mFrom.mY};
  if (!mEdit->mHasMoved && std::hypot(delta.mX, delta.mY) < MinDrag) {
    return;
  }
  mEdit->mHasMoved = true;

  const auto& pose = mEdit->mStart.mPose;
  const auto& size = mEdit->mStart.mMaximumPhysicalSize;
  const auto scale = mAbove.mScale;
  switch (mEdit->mKind) {
    case Edit::Kind::SeatDrag:
      this->ApplyEdit(DragInSeatView(mSeat, pose, size, delta), size);
      break;
    case Edit::Kind::Resize:
      this->ApplyEdit(
        pose, DragCorner(mSeat, pose, size, mEdit->mCorner, delta));
      break;
    case Edit::Kind::AboveDrag:
      if (scale > 0) {
        this->ApplyEdit(
          DragFromAbove(pose, delta.mX / scale, delta.mY / scale), size);
      }
      break;
    case Edit::Kind::Turn:
      if (scale > 0) {
        // The grip is behind the kneeboard, which turns its back to it. Where
        // on the grip the pointer is doesn't matter.
        const auto [center, grip] = this->GetTurnGrip(mEdit->mStart);
        this->ApplyEdit(
          TurnTo(
            pose,
            (center.mX - (grip.mX + delta.mX)) / scale,
            (center.mY - (grip.mY + delta.mY)) / scale),
          size);
      }
      break;
    case Edit::Kind::Keys:
      break;
  }
}

void KneeboardLayoutPage::ApplyEdit(
  const VRPose& pose,
  const Geometry2D::Size<float> size) {
  const auto view = FindView(mShown, mEdit->mID);
  auto settings = view->mVR.GetIndependentSettings();
  settings.mPose = pose;
  settings.mMaximumPhysicalSize = size;
  view->mVR.SetIndependentSettings(settings);
  this->Redraw();
  this->RefreshCard();
}

void KneeboardLayoutPage::InterruptEdit() {
  this->FinishEdit(mEdit && mEdit->mKind == Edit::Kind::Keys);
}

void KneeboardLayoutPage::FinishEdit(const bool save) {
  if (!mEdit) {
    return;
  }
  const auto edit = std::move(*mEdit);
  // First: releasing the pointer calls this again
  mEdit.reset();
  if (edit.mElement) {
    edit.mElement.ReleasePointerCaptures();
  }

  const auto view = FindView(mShown, edit.mID);
  auto settings = view->mVR.GetIndependentSettings();
  const auto hasMoved = settings.mPose != edit.mStart.mPose;
  const auto hasResized =
    settings.mMaximumPhysicalSize != edit.mStart.mMaximumPhysicalSize;
  if (save && (hasMoved || hasResized)) {
    this->ChangeVR(edit.mID, [=](VRSettings& it) {
      if (hasMoved) {
        it.mPose = settings.mPose;
      }
      if (hasResized) {
        it.mMaximumPhysicalSize = settings.mMaximumPhysicalSize;
      }
    });
    if (hasMoved) {
      this->Announce(DescribeFullPosition(settings.mPose));
    } else {
      this->Announce(to_string(DescribeSize(settings.mMaximumPhysicalSize)));
    }
  } else {
    settings.mPose = edit.mStart.mPose;
    settings.mMaximumPhysicalSize = edit.mStart.mMaximumPhysicalSize;
    view->mVR.SetIndependentSettings(settings);
  }
  this->Redraw();
  this->RefreshCard();
}

void KneeboardLayoutPage::OnPagePreviewKeyDown(
  const IInspectable&,
  const Input::KeyRoutedEventArgs& args) {
  if (args.Key() == VirtualKey::Escape && mEdit) {
    args.Handled(true);
    this->FinishEdit(false);
  }
}

void KneeboardLayoutPage::OnPageKeyDown(
  const IInspectable&,
  const Input::KeyRoutedEventArgs& args) {
  if (IsUndoKey(args)) {
    args.Handled(true);
    this->Undo();
  }
}

void KneeboardLayoutPage::OnKneeboardKeyDown(
  const winrt::guid& id,
  const Canvas& canvas,
  const Input::KeyRoutedEventArgs& args) {
  if (args.KeyStatus().IsMenuKeyDown) {
    return;
  }
  const auto key = args.Key();
  const auto isControl = IsKeyDown(VirtualKey::Control);
  const auto isShift = IsKeyDown(VirtualKey::Shift);
  const auto isRepeat = args.KeyStatus().WasKeyDown;
  const auto isDragging = mEdit && mEdit->mKind != Edit::Kind::Keys;

  if (key == VirtualKey::Delete && !isControl && !isShift) {
    args.Handled(true);
    // Holding it must not delete them all
    if (!isRepeat && !isDragging) {
      this->Select(id);
      mFocusNext = canvas;
      this->DeleteSelected();
    }
    return;
  }

  const auto step = GetStep(key);
  if (!step) {
    return;
  }
  args.Handled(true);
  const auto isArrow = *step != Step::Farther && *step != Step::Nearer;
  if (isDragging || (!isArrow && (isControl || isShift))) {
    return;
  }
  if (isControl) {
    this->SelectNeighbor(
      canvas, (*step == Step::Right || *step == Step::Down) ? 1 : -1);
    return;
  }
  if (!mEdit) {
    // Escape put it back, or the focus came from somewhere else
    if (isRepeat) {
      return;
    }
    if (!this->BeginEdit({.mKind = Edit::Kind::Keys, .mID = id})) {
      const auto view = FindView(mShown, id);
      if (view && view->mVR.GetType() == ViewType::HorizontalMirror) {
        this->Announce(
          std::format(
            _("{} follows {}, so it can't be moved."),
            view->mName,
            this->GetSourceName(*view)));
      }
      return;
    }
  }
  mEdit->mKeys.insert(key);

  const auto now = FindView(mShown, id)->mVR.GetIndependentSettings();
  if (isShift) {
    const auto& size = now.mMaximumPhysicalSize;
    this->ApplyEdit(
      now.mPose,
      canvas == SeatCanvas() ? StepSizeInSeatView(mSeat, now.mPose, size, *step)
                             : StepSize(size, *step));
    return;
  }
  this->ApplyEdit(
    canvas == SeatCanvas()
      ? StepInSeatView(mSeat, now.mPose, now.mMaximumPhysicalSize, *step)
      : StepFromAbove(now.mPose, *step),
    now.mMaximumPhysicalSize);
}

void KneeboardLayoutPage::Enqueue(std::function<void(Kneeboards&)> change) {
  ++mPendingChanges;
  mKneeboard->ChangeKneeboards(mProfile, change, [weak = get_weak()]() {
    if (const auto self = weak.get()) {
      --self->mPendingChanges;
      self->Refresh();
    }
  });
}

void KneeboardLayoutPage::Change(
  std::function<winrt::guid(Kneeboards&)> change) {
  this->Enqueue([weak = get_weak(), change](Kneeboards& k) {
    const auto before = k;
    const auto id = change(k);
    if (const auto self = weak.get()) {
      self->mUndo.Add(before, k, id);
    }
  });
}

void KneeboardLayoutPage::ChangeVR(
  const winrt::guid& id,
  std::function<void(VRSettings&)> change) {
  const auto apply = [id, change](Kneeboards& k) {
    // It may be gone, or have become a mirror since
    const auto view = FindView(k, id);
    if (view && view->mVR.GetType() == ViewType::Independent) {
      auto settings = view->mVR.GetIndependentSettings();
      change(settings);
      view->mVR.SetIndependentSettings(settings);
    }
    return id;
  };
  apply(mShown);
  this->Change(apply);
  this->Redraw();
}

void KneeboardLayoutPage::RefreshSoon() {
  this->DispatcherQueue().TryEnqueue([weak = get_weak()]() {
    if (const auto self = weak.get()) {
      self->Refresh();
    }
  });
}

void KneeboardLayoutPage::Refresh() {
  if (mHasLeft || mPendingChanges > 0 || this->IsGone()) {
    // If it's gone, the window is about to leave this page
    return;
  }
  auto k = mKneeboard->GetKneeboards();
  mUndo.Update(k);

  if (mEdit) {
    const auto saved = FindView(k, mEdit->mID);
    auto settings = saved && saved->mVR.GetType() == ViewType::Independent
      ? std::optional {saved->mVR.GetIndependentSettings()}
      : std::nullopt;
    if (
      settings && settings->mPose == mEdit->mStart.mPose
      && settings->mMaximumPhysicalSize == mEdit->mStart.mMaximumPhysicalSize) {
      const auto edited =
        FindView(mShown, mEdit->mID)->mVR.GetIndependentSettings();
      settings->mPose = edited.mPose;
      settings->mMaximumPhysicalSize = edited.mMaximumPhysicalSize;
      saved->mVR.SetIndependentSettings(*settings);
    } else {
      // Something else moved or deleted it
      this->FinishEdit(false);
    }
  }
  mShown = std::move(k);
  const auto& views = mShown.mViews.mViews;

  if (!FindView(mShown, mSelected)) {
    mFields.DiscardEditedText();
    mSelected = views.empty() ? winrt::guid {} : views.front().mGuid;
  }

  std::erase_if(mBoards, [&](const Board& board) {
    if (std::ranges::contains(views, board.mID, &ViewSettings::mGuid)) {
      return false;
    }
    for (const auto& control: {board.mSeat.mControl, board.mAbove.mControl}) {
      const auto children = control.Parent().as<Canvas>().Children();
      uint32_t index {};
      if (children.IndexOf(control, index)) {
        children.RemoveAt(index);
      }
    }
    return true;
  });
  for (const auto& view: views) {
    if (!std::ranges::contains(mBoards, view.mGuid, &Board::mID)) {
      mBoards.push_back({
        view.mGuid,
        this->MakeShape(view.mGuid, SeatCanvas()),
        this->MakeShape(view.mGuid, AboveCanvas()),
      });
    }
  }

  this->Redraw();
  this->RefreshCard();

  UndoButton().IsEnabled(mUndo.CanUndo());
  const auto isFull = views.size() >= MaxViewCount;
  AddButton().IsEnabled(!isFull);
  const auto reason = isFull
    ? to_hstring(
        std::format(_("{} kneeboards is the most you can have."), MaxViewCount))
    : hstring {};
  AutomationProperties::SetHelpText(AddButton(), reason);
  AutomationProperties::SetFullDescription(AddButton(), reason);
  ToolTipService::SetToolTip(
    AddButtonFrame(), isFull ? box_value(reason) : nullptr);
  HintText().Text(
    views.empty()
      ? _(L"No kneeboards yet. Add one, then drag it into place.")
      : _(L"Dragging in the view from your seat moves a kneeboard around you "
          L"at "
          L"the same distance. Drag it in the view from above to bring it "
          L"nearer or turn it. Arrow keys move it 1 cm, Page Up and Page Down "
          L"change its distance, Shift and an arrow resizes it, Ctrl and an "
          L"arrow selects another one, and Delete deletes it."));

  if (mFocusNext) {
    const auto canvas = *mFocusNext;
    mFocusNext.reset();
    if (!views.empty()) {
      this->FocusSelected(canvas);
    } else {
      AddButton().Focus(FocusState::Programmatic);
    }
  }
}

void KneeboardLayoutPage::OnTabInto(
  const Canvas& canvas,
  const Input::GettingFocusEventArgs& args) {
  const auto isNext = args.Direction() == Input::FocusNavigationDirection::Next;
  if (
    !isNext && args.Direction() != Input::FocusNavigationDirection::Previous) {
    return;
  }
  const auto board = std::ranges::find(mBoards, mSelected, &Board::mID);
  if (board == mBoards.end()) {
    return;
  }
  // Going past with the Tab key must not select another one
  const auto control = this->GetShape(*board, canvas).mControl;
  if (control.Visibility() == Visibility::Visible) {
    args.TrySetNewFocusedElement(control);
    return;
  }
  // It isn't in this drawing, so go on to what's after or before it
  const auto isSeat = canvas == SeatCanvas();
  if (isSeat && !isNext) {
    args.TrySetNewFocusedElement(DoneButton());
  } else if (!isSeat && isNext) {
    args.TrySetNewFocusedElement(KneeboardList());
  } else if (NotInViewButtons().Children().Size() > 0) {
    args.TrySetNewFocusedElement(NotInViewButtons().Children().GetAt(0));
  }
}

void KneeboardLayoutPage::FocusSelected(const Canvas& canvas) {
  const auto it = std::ranges::find(mBoards, mSelected, &Board::mID);
  if (it == mBoards.end()) {
    return;
  }
  const auto preferred = this->GetShape(*it, canvas).mControl;
  // It isn't always in the view from the seat
  const auto control = preferred.Visibility() == Visibility::Visible
    ? preferred
    : it->mAbove.mControl;
  control.UpdateLayout();
  control.Focus(FocusState::Programmatic);
}

void KneeboardLayoutPage::Redraw() {
  if (SeatCanvas().ActualWidth() <= 0 || AboveCanvas().ActualWidth() <= 0) {
    return;
  }
  const auto& views = mShown.mViews.mViews;
  const auto resolved = views
    | std::views::transform([&](const ViewSettings& view) {
                          return ResolveSettings(view, views);
                        })
    | std::ranges::to<std::vector>();

  mSeat = SeatCamera::ForWidth(static_cast<float>(SeatCanvas().ActualWidth()));
  std::vector<KneeboardChoice> notInView;
  std::optional<Control> focus;
  for (std::size_t i = 0; i < views.size(); ++i) {
    const auto& view = views.at(i);
    const auto board = std::ranges::find(mBoards, view.mGuid, &Board::mID);
    if (board == mBoards.end()) {
      continue;
    }
    const auto& settings = resolved.at(i);
    const auto corners = settings
      ? ProjectKneeboard(mSeat, settings->mPose, settings->mMaximumPhysicalSize)
      : std::nullopt;
    if (corners) {
      this->PlaceShape(board->mSeat, SeatCanvas(), *corners, view, *settings);
      continue;
    }
    notInView.push_back({view.mGuid, view.mName});
    if (board->mSeat.mControl.FocusState() != FocusState::Unfocused) {
      focus = board->mAbove.mControl;
    }
    board->mSeat.mControl.Visibility(Visibility::Collapsed);
  }
  this->RedrawAbove(resolved);
  this->RedrawGrips(resolved);
  if (!mEdit || mEdit->mKind == Edit::Kind::Keys) {
    // It would move the drawing under the pointer. A drag redraws when it ends.
    this->ShowNotInView(notInView);
  }
  if (focus) {
    focus->Focus(FocusState::Programmatic);
  }
}

void KneeboardLayoutPage::RedrawAbove(
  const std::vector<std::optional<VRSettings>>& resolved) {
  const auto& views = mShown.mViews.mViews;
  std::vector<std::array<Vec3, 4>> corners;
  for (const auto& settings: resolved) {
    if (settings) {
      corners.push_back(
        GetCorners(settings->mPose, settings->mMaximumPhysicalSize));
    }
  }
  const auto canvas = AboveCanvas();
  if (!mEdit) {
    // Otherwise the drawing would move under the pointer
    mAbove = AboveCamera::ForKneeboards(
      static_cast<float>(canvas.ActualWidth()),
      static_cast<float>(canvas.ActualHeight()),
      corners);
  }

  if (mDrawnAbove != std::tuple {mAbove.mScale, mAbove.mCenterX, mAbove.mCenterY}) {
    mDrawnAbove = {mAbove.mScale, mAbove.mCenterX, mAbove.mCenterY};
    DrawCockpitFromAbove(AboveBackdrop(), mAbove);
  }

  const auto diameter = static_cast<double>(mAbove.mScale);
  HalfMeter().Width(diameter);
  HalfMeter().Height(diameter);
  Canvas::SetLeft(HalfMeter(), mAbove.mCenterX - (diameter / 2));
  Canvas::SetTop(HalfMeter(), mAbove.mCenterY - (diameter / 2));
  // Inside the ring, on the right, where kneeboards rarely are
  HalfMeterText().Measure({1000, 1000});
  Canvas::SetLeft(
    HalfMeterText(),
    mAbove.mCenterX + (diameter * 0.48) - HalfMeterText().DesiredSize().Width);
  Canvas::SetTop(HalfMeterText(), mAbove.mCenterY - (diameter * 0.17));
  // Below the drawn shoulders, if there's room
  HeadText().Measure({1000, 1000});
  const auto headText = HeadText().DesiredSize();
  Canvas::SetLeft(HeadText(), mAbove.mCenterX - (headText.Width / 2));
  Canvas::SetTop(
    HeadText(),
    std::min(
      mAbove.mCenterY + (0.16 * diameter),
      AboveCanvas().ActualHeight() - headText.Height - 4));

  auto next = corners.begin();
  for (std::size_t i = 0; i < views.size(); ++i) {
    const auto board =
      std::ranges::find(mBoards, views.at(i).mGuid, &Board::mID);
    if (!resolved.at(i)) {
      if (board != mBoards.end()) {
        board->mAbove.mControl.Visibility(Visibility::Collapsed);
      }
      continue;
    }
    std::array<Point, 4> points;
    std::ranges::transform(*next++, points.begin(), [&](const Vec3& it) {
      return mAbove.Project(it);
    });
    if (board != mBoards.end()) {
      this->PlaceShape(
        board->mAbove, canvas, points, views.at(i), *resolved.at(i));
    }
  }
}

void KneeboardLayoutPage::PlaceShape(
  const Shape& shape,
  const Canvas& canvas,
  const std::span<const Point> points,
  const ViewSettings& view,
  const VRSettings& settings) {
  // Room for the focus rectangle
  constexpr float margin = 4;
  const auto [left, right] =
    std::ranges::minmax(points | std::views::transform(&Point::mX));
  const auto [top, bottom] =
    std::ranges::minmax(points | std::views::transform(&Point::mY));
  const Point origin {left - margin, top - margin};
  const auto relative = points | std::views::transform([&](const Point& it) {
                          return Point {it.mX - origin.mX, it.mY - origin.mY};
                        })
    | std::ranges::to<std::vector>();

  const auto& control = shape.mControl;
  Canvas::SetLeft(control, origin.mX);
  Canvas::SetTop(control, origin.mY);
  control.Width(right - left + (2 * margin));
  control.Height(bottom - top + (2 * margin));
  shape.mTarget.Points(ToPoints(relative));
  shape.mPolygon.Points(ToPoints(relative));
  shape.mPage->Place(std::span<const Point, 4> {relative});

  const auto isSelected = view.mGuid == mSelected;
  const auto style = [this](const wchar_t* key) {
    return Resources()
      .Lookup(box_value(key))
      .as<winrt::Microsoft::UI::Xaml::Style>();
  };
  shape.mPolygon.Style(GetAppStyle(
    isSelected ? L"SelectedKneeboardShapeStyle" : L"KneeboardShapeStyle"));
  shape.mLabel.Style(style(isSelected ? L"SelectedLabelStyle" : L"LabelStyle"));
  shape.mName.Style(
    style(isSelected ? L"SelectedLabelTextStyle" : L"LabelTextStyle"));
  shape.mName.Text(to_hstring(view.mName));
  Canvas::SetZIndex(control, isSelected ? 1 : 0);

  // From above, they're too close together for all the names
  shape.mLabel.Visibility(VisibleIf(isSelected || canvas == SeatCanvas()));
  // The turn grip is above it, seen from above
  shape.mLabel.Measure({1000, 1000});
  const auto label = shape.mLabel.DesiredSize();
  const auto fit = [](const double value, const double size, const double max) {
    return std::max(2.0, std::min(value, max - size - 2));
  };
  Canvas::SetLeft(
    shape.mLabel,
    fit(
      ((left + right) / 2) - (label.Width / 2),
      label.Width,
      canvas.ActualWidth())
      - origin.mX);
  Canvas::SetTop(
    shape.mLabel,
    fit(
      canvas == SeatCanvas() ? top - label.Height - 6 : bottom + 6,
      label.Height,
      canvas.ActualHeight())
      - origin.mY);

  auto name =
    std::format("{}, {}", view.mName, DescribeFullPosition(settings.mPose));
  if (view.mVR.GetType() == ViewType::HorizontalMirror) {
    name += std::format(_(", follows {}"), this->GetSourceName(view));
  }
  AutomationProperties::SetName(control, to_hstring(name));
  AutomationProperties::SetItemStatus(
    control, isSelected ? _(L"Selected") : L"");
  control.Visibility(Visibility::Visible);
}

std::pair<KneeboardLayoutPage::Point, KneeboardLayoutPage::Point>
KneeboardLayoutPage::GetTurnGrip(const VRSettings& settings) const {
  const auto& pose = settings.mPose;
  const auto center = mAbove.Project({pose.mX, 0, pose.mZ});
  // Clear of the kneeboard
  const auto length = 26
    + (std::abs(std::sin(pose.mRX)) * settings.mMaximumPhysicalSize.mHeight / 2
       * mAbove.mScale);
  return {
    center,
    {
      center.mX - (std::sin(pose.mRY) * length),
      center.mY - (std::cos(pose.mRY) * length),
    },
  };
}

void KneeboardLayoutPage::RedrawGrips(
  const std::vector<std::optional<VRSettings>>& resolved) {
  const auto& views = mShown.mViews.mViews;
  const auto view = std::ranges::find(views, mSelected, &ViewSettings::mGuid);
  const auto settings =
    view != views.end() && view->mVR.GetType() == ViewType::Independent
    ? resolved.at(view - views.begin())
    : std::nullopt;
  const auto place = [](const FrameworkElement& grip, const Point& center) {
    Canvas::SetLeft(grip, center.mX - (GripTargetSize / 2));
    Canvas::SetTop(grip, center.mY - (GripTargetSize / 2));
  };

  const auto corners = settings
    ? ProjectKneeboard(mSeat, settings->mPose, settings->mMaximumPhysicalSize)
    : std::nullopt;
  for (std::size_t i = 0; i < mCornerGrips.size(); ++i) {
    mCornerGrips.at(i).Visibility(VisibleIf(corners.has_value()));
    if (corners) {
      place(mCornerGrips.at(i), corners->at(i));
    }
  }

  mTurnGrip.Visibility(VisibleIf(settings.has_value()));
  mTurnStem.Visibility(VisibleIf(settings.has_value()));
  if (!settings) {
    return;
  }
  const auto [center, grip] = this->GetTurnGrip(*settings);
  place(mTurnGrip, grip);
  mTurnStem.X1(center.mX);
  mTurnStem.Y1(center.mY);
  mTurnStem.X2(grip.mX);
  mTurnStem.Y2(grip.mY);
}

void KneeboardLayoutPage::ShowNotInView(
  const std::vector<KneeboardChoice>& kneeboards) {
  const auto buttons = NotInViewButtons().Children();
  // Replacing them would take the focus away
  if (kneeboards != mNotInView) {
    mNotInView = kneeboards;
    buttons.Clear();
    for (const auto& [id, name]: kneeboards) {
      Button button;
      button.Content(box_value(to_hstring(name)));
      AutomationProperties::SetName(
        button,
        to_hstring(
          std::format(_("Select {}, not in the view from your seat"), name)));
      button.Click([weak = get_weak(), id](auto&&, auto&&) {
        if (const auto self = weak.get()) {
          self->Select(id);
        }
      });
      buttons.Append(button);
    }
  }
  for (uint32_t i = 0; i < buttons.Size(); ++i) {
    const auto button = buttons.GetAt(i).as<Button>();
    const auto isSelected = kneeboards.at(i).mID == mSelected;
    button.Style(
      GetAppStyle(isSelected ? L"AccentButtonStyle" : L"DefaultButtonStyle"));
    AutomationProperties::SetItemStatus(
      button, isSelected ? _(L"Selected") : L"");
  }
  NotInView().Visibility(VisibleIf(!kneeboards.empty()));
}

std::string KneeboardLayoutPage::GetSourceName(const ViewSettings& mirror) {
  const auto source = FindView(mShown, mirror.mVR.GetMirrorOfGUID());
  return source ? source->mName : _("a kneeboard that's gone");
}

void KneeboardLayoutPage::RefreshCard() {
  mRefreshing = true;
  const scope_exit done([this]() { mRefreshing = false; });

  const auto& views = mShown.mViews.mViews;
  const auto view = FindView(mShown, mSelected);
  Card().Visibility(VisibleIf(view));
  if (!view) {
    return;
  }

  ShowChoices(
    KneeboardList(),
    mListChoices,
    views | std::views::transform([](const ViewSettings& it) {
      return KneeboardChoice {it.mGuid, it.mName};
    }) | std::ranges::to<std::vector>(),
    mSelected);
  const auto settings = ResolveSettings(*view, views);
  std::string distance = settings ? std::format(
                                      _("{} from your eyes"),
                                      FormatOffset(
                                        Vec3 {
                                          settings->mPose.mX,
                                          settings->mPose.mEyeY,
                                          settings->mPose.mZ,
                                        }
                                          .Length()))
                                  : _("No position in VR");
  if (view->mVR.GetType() == ViewType::HorizontalMirror) {
    distance =
      std::format(_("Follows {}. {}"), this->GetSourceName(*view), distance);
  }
  DistanceText().Text(to_hstring(distance));
  AutomationProperties::SetName(
    MoreSettingsButton(),
    to_hstring(std::format(_("More settings for {}"), view->mName)));
  AutomationProperties::SetName(
    DeleteButton(), to_hstring(std::format(_("Delete {}"), view->mName)));
  mFields.Show(settings, view->mVR.GetType() == ViewType::Independent);
}

void KneeboardLayoutPage::Select(const winrt::guid& id) {
  if (id == mSelected || mHasLeft || !FindView(mShown, id)) {
    return;
  }
  this->InterruptEdit();
  // The fields are about to show another kneeboard, but they only lose the
  // focus later
  mFields.SaveEditedText();
  mFields.DiscardEditedText();
  mSelected = id;
  this->Redraw();
  this->RefreshCard();
}

void KneeboardLayoutPage::SelectNeighbor(const Canvas& canvas, const int by) {
  const auto& views = mShown.mViews.mViews;
  const auto count = std::ssize(views);
  auto i =
    std::ranges::find(views, mSelected, &ViewSettings::mGuid) - views.begin();
  for (auto tries = count; tries > 0; --tries) {
    i = (i + by + count) % count;
    const auto board =
      std::ranges::find(mBoards, views.at(i).mGuid, &Board::mID);
    if (
      board != mBoards.end()
      && this->GetShape(*board, canvas).mControl.Visibility()
        == Visibility::Visible) {
      this->Select(views.at(i).mGuid);
      this->FocusSelected(canvas);
      return;
    }
  }
}

void KneeboardLayoutPage::OnKneeboardChosen(
  const IInspectable&,
  const IInspectable&) {
  const auto id = GetChoice(KneeboardList(), mListChoices);
  if (!mRefreshing && id) {
    this->Select(*id);
  }
}

void KneeboardLayoutPage::OnDropDownClosed(
  const IInspectable&,
  const IInspectable&) {
  this->RefreshSoon();
}

void KneeboardLayoutPage::OnUndoClick(
  const IInspectable&,
  const IInspectable&) {
  this->Undo();
}

void KneeboardLayoutPage::Undo() {
  if (mEdit && mEdit->mKind != Edit::Kind::Keys) {
    return;
  }
  this->InterruptEdit();
  this->Enqueue([weak = get_weak(), profile = mProfile](Kneeboards& k) {
    const auto self = weak.get();
    if (!self) {
      return;
    }
    const auto undone =
      self->mUndo.Undo(k, GetAvailableApps(self->mKneeboard.get()));
    if (!undone) {
      return;
    }
    if (FindView(k, undone->mID)) {
      self->mFields.DiscardEditedText();
      self->mSelected = undone->mID;
    }
    // Keys go to the kneeboard with the focus, so it must be the selected one.
    // The button can't keep the focus if there's nothing else to undo.
    for (auto&& board: self->mBoards) {
      if (board.mSeat.mControl.FocusState() != FocusState::Unfocused) {
        self->mFocusNext = self->SeatCanvas();
      } else if (board.mAbove.mControl.FocusState() != FocusState::Unfocused) {
        self->mFocusNext = self->AboveCanvas();
      }
    }
    if (
      self->UndoButton().FocusState() != FocusState::Unfocused
      && !self->mUndo.CanUndo()) {
      self->mFocusNext = self->AboveCanvas();
    }
    if (undone->mIsDeletion) {
      // The Kneeboards page offers the last one that's still deleted
      const auto last = self->mUndo.GetLastDeletion();
      KneeboardsPage::OfferUndo(
        last.transform([profile](KneeboardsUndo::Entry entry) {
          return KneeboardsPage::DeletedKneeboard {
            .mBefore = entry.mBefore,
            .mID = entry.mID,
            .mName = FindView(entry.mBefore, entry.mID)->mName,
            .mProfile = profile,
          };
        }));
    }
    self->Announce(_("Undone"));
  });
}

OpenKneeboard::fire_and_forget KneeboardLayoutPage::OnAddClick(
  IInspectable,
  IInspectable) {
  const auto self = get_strong();
  mFields.SaveEditedText();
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
  this->Change([weak = get_weak(), name](Kneeboards& k) {
    const auto id = AddKneeboard(k, name);
    if (!id) {
      return winrt::guid {};
    }
    if (const auto self = weak.get()) {
      self->mFields.DiscardEditedText();
      self->mSelected = *id;
      self->mFocusNext = self->AboveCanvas();
      self->Announce(std::format(_("{} added"), FindView(k, *id)->mName));
    }
    return *id;
  });
}

OpenKneeboard::fire_and_forget KneeboardLayoutPage::OnRenameClick(
  IInspectable,
  IInspectable) {
  const auto self = get_strong();
  const auto id = mSelected;
  const auto view = FindView(mShown, id);
  if (!view) {
    co_return;
  }
  // The page can be gone by the time the dialog closes
  const auto xamlRoot = this->XamlRoot();
  const auto name =
    co_await AskKneeboardName(xamlRoot, view->mName, /* isNew = */ false);
  if (name.empty()) {
    co_return;
  }
  if (this->IsGone() || !FindView(mShown, id)) {
    co_await ShowSomethingChanged(xamlRoot, _("Nothing was renamed"));
    co_return;
  }
  this->Change([id, name](Kneeboards& k) {
    if (const auto it = FindView(k, id)) {
      it->mName = name;
    }
    return id;
  });
}

void KneeboardLayoutPage::OnDeleteClick(
  const IInspectable&,
  const IInspectable&) {
  this->DeleteSelected();
}

void KneeboardLayoutPage::DeleteSelected() {
  this->InterruptEdit();
  this->Change([weak = get_weak(), id = mSelected, profile = mProfile](
                 Kneeboards& k) {
    const auto view = FindView(k, id);
    if (!view) {
      return id;
    }
    const auto name = view->mName;
    const auto index = view - k.mViews.mViews.data();
    KneeboardsPage::OfferUndo(
      KneeboardsPage::DeletedKneeboard {
        .mBefore = k,
        .mID = id,
        .mName = name,
        .mProfile = profile,
      });
    DeleteKneeboard(k, id);

    const auto self = weak.get();
    if (!self) {
      return id;
    }
    const auto& views = k.mViews.mViews;
    self->mFields.DiscardEditedText();
    if (views.empty()) {
      self->mFocusNext = self->AboveCanvas();
    } else {
      self->mSelected = views.at(std::min(index, std::ssize(views) - 1)).mGuid;
    }
    self->Announce(std::format(_("{} deleted. Ctrl+Z brings it back."), name));
    return id;
  });
}

void KneeboardLayoutPage::OnMoreSettingsClick(
  const IInspectable&,
  const IInspectable&) {
  const auto id = mSelected;
  if (
    Frame().Navigate(
      xaml_typename<OpenKneeboardApp::KneeboardPage>(), box_value(id))) {
    this->SelectOnReturn(id);
  }
}

void KneeboardLayoutPage::OnAssignAppsClick(
  const IInspectable&,
  const IInspectable&) {
  const auto id = mSelected;
  if (AssignAppsPage::Open(Frame(), {.mKneeboard = id})) {
    this->SelectOnReturn(id);
  }
}

void KneeboardLayoutPage::SelectOnReturn(const winrt::guid& id) {
  // Back makes a new page
  const auto backStack = Frame().BackStack();
  backStack.SetAt(
    backStack.Size() - 1,
    {xaml_typename<OpenKneeboardApp::KneeboardLayoutPage>(),
     box_value(id),
     nullptr});
}

void KneeboardLayoutPage::OnDoneClick(
  const IInspectable&,
  const IInspectable&) {
  if (Frame().CanGoBack()) {
    Frame().GoBack();
  } else {
    Frame().Navigate(xaml_typename<OpenKneeboardApp::KneeboardsPage>());
  }
}

void KneeboardLayoutPage::Announce(const std::string& text) {
  implementation::Announce(TitleText(), text);
}

}// namespace winrt::OpenKneeboardApp::implementation

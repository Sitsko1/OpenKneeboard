// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

// clang-format off
#include "pch.h"
// clang-format on

#include "CockpitDrawing.h"
#include "KneeboardControls.h"
#include "KneeboardLayoutPage.g.h"

#include <OpenKneeboard/Events.hpp>
#include <OpenKneeboard/KneeboardLayout.hpp>
#include <OpenKneeboard/KneeboardsUndo.hpp>

#include <OpenKneeboard/audited_ptr.hpp>

#include <winrt/Microsoft.UI.Xaml.Navigation.h>
#include <winrt/Microsoft.UI.Xaml.Shapes.h>
#include <winrt/Windows.System.h>

#include <array>
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace OpenKneeboard {
class KneeboardState;
}// namespace OpenKneeboard

namespace winrt::OpenKneeboardApp::implementation {

struct KneeboardLayoutPage : KneeboardLayoutPageT<KneeboardLayoutPage>,
                             OpenKneeboard::EventReceiver {
  using IInspectable = Windows::Foundation::IInspectable;

  KneeboardLayoutPage();
  ~KneeboardLayoutPage();

  void OnNavigatedTo(
    const Microsoft::UI::Xaml::Navigation::NavigationEventArgs&);
  void OnNavigatedFrom(
    const Microsoft::UI::Xaml::Navigation::NavigationEventArgs&);

  void OnSizeChanged(
    const IInspectable&,
    const Microsoft::UI::Xaml::SizeChangedEventArgs&);
  void OnCanvasSizeChanged(
    const IInspectable&,
    const Microsoft::UI::Xaml::SizeChangedEventArgs&);
  void OnPagePreviewKeyDown(
    const IInspectable&,
    const Microsoft::UI::Xaml::Input::KeyRoutedEventArgs&);
  void OnPageKeyDown(
    const IInspectable&,
    const Microsoft::UI::Xaml::Input::KeyRoutedEventArgs&);

  void OnUndoClick(const IInspectable&, const IInspectable&);
  OpenKneeboard::fire_and_forget OnAddClick(IInspectable, IInspectable);
  OpenKneeboard::fire_and_forget OnRenameClick(IInspectable, IInspectable);
  void OnDoneClick(const IInspectable&, const IInspectable&);
  void OnKneeboardChosen(const IInspectable&, const IInspectable&);
  void OnDropDownClosed(const IInspectable&, const IInspectable&);
  void OnMoreSettingsClick(const IInspectable&, const IInspectable&);
  void OnAssignAppsClick(const IInspectable&, const IInspectable&);
  void OnDeleteClick(const IInspectable&, const IInspectable&);

  /// Another profile is active
  bool IsGone() const;

  /// Call before the window closes. Also saves what a key that's still held
  /// did.
  void SaveEditedText();

 private:
  using VRSettings = OpenKneeboard::IndependentViewVRSettings;
  using Point = OpenKneeboard::KneeboardLayout::Point;
  using Canvas = Microsoft::UI::Xaml::Controls::Canvas;
  using UIElement = Microsoft::UI::Xaml::UIElement;

  /// A kneeboard in one of the drawings
  struct Shape {
    Microsoft::UI::Xaml::Controls::ContentControl mControl {nullptr};
    /// Takes the pointer around the edges too: from above, an upright kneeboard
    /// is only a line
    Microsoft::UI::Xaml::Shapes::Polygon mTarget {nullptr};
    Microsoft::UI::Xaml::Shapes::Polygon mPolygon {nullptr};
    std::optional<PageDrawing> mPage;
    Microsoft::UI::Xaml::Controls::Border mLabel {nullptr};
    Microsoft::UI::Xaml::Controls::TextBlock mName {nullptr};
  };
  struct Board {
    winrt::guid mID;
    Shape mSeat;
    Shape mAbove;
  };

  /// Something the user is still doing. It's only drawn, and saved at the end.
  struct Edit {
    enum class Kind {
      SeatDrag,
      AboveDrag,
      Turn,
      Resize,
      Keys,
    };
    Kind mKind {};
    winrt::guid mID;
    VRSettings mStart;

    /// Has captured the pointer
    UIElement mElement {nullptr};
    Point mFrom;
    std::size_t mCorner {};
    bool mHasMoved {false};

    std::set<Windows::System::VirtualKey> mKeys;
  };

  winrt::apartment_context mUIThread {};
  OpenKneeboard::audited_ptr<OpenKneeboard::KneeboardState> mKneeboard;
  winrt::guid mProfile;
  OpenKneeboard::KneeboardsUndo mUndo;

  /// What's drawn: the saved ones, with what isn't saved yet
  OpenKneeboard::Kneeboards mShown;
  winrt::guid mSelected;
  std::optional<Edit> mEdit;

  OpenKneeboard::KneeboardLayout::SeatCamera mSeat {};
  OpenKneeboard::KneeboardLayout::AboveCamera mAbove {};
  /// What the cockpit from above was last drawn for: scale, and center
  std::tuple<float, float, float> mDrawnAbove {};
  std::vector<Board> mBoards;
  std::array<Microsoft::UI::Xaml::Controls::Grid, 4> mCornerGrips {
    nullptr,
    nullptr,
    nullptr,
    nullptr};
  Microsoft::UI::Xaml::Controls::Grid mTurnGrip {nullptr};
  Microsoft::UI::Xaml::Shapes::Line mTurnStem {nullptr};

  KneeboardFields mFields;
  std::vector<KneeboardChoice> mListChoices;
  std::vector<KneeboardChoice> mNotInView;

  /// The controls are being filled in, not changed by the user
  bool mRefreshing = false;
  bool mHasLeft = false;
  /// Not saved yet, so refreshing would show the old values
  std::size_t mPendingChanges = 0;
  /// Move the focus to the selected kneeboard, in this drawing, once it's there
  std::optional<Canvas> mFocusNext;

  Shape MakeShape(const winrt::guid&, const Canvas&);
  Microsoft::UI::Xaml::Controls::Grid
  MakeGrip(const Canvas&, Edit::Kind, std::size_t corner);
  void AddPointerEvents(
    const UIElement&,
    std::function<winrt::guid()> getID,
    Edit::Kind,
    std::size_t corner);
  /// The drawing where that is dragged
  Canvas GetCanvas(Edit::Kind);
  Shape& GetShape(Board&, const Canvas&) const;

  void Refresh();
  void RefreshSoon();
  void Redraw();
  void RedrawAbove(const std::vector<std::optional<VRSettings>>&);
  /// The kneeboard's center, and the grip's
  std::pair<Point, Point> GetTurnGrip(const VRSettings&) const;
  void RedrawGrips(const std::vector<std::optional<VRSettings>>&);
  void PlaceShape(
    const Shape&,
    const Canvas&,
    std::span<const Point>,
    const OpenKneeboard::ViewSettings&,
    const VRSettings&);
  void ShowNotInView(const std::vector<KneeboardChoice>&);
  void RefreshCard();
  void FocusSelected(const Canvas&);
  void OnTabInto(
    const Canvas&,
    const Microsoft::UI::Xaml::Input::GettingFocusEventArgs&);

  void Select(const winrt::guid&);
  void SelectNeighbor(const Canvas&, int by);
  void OnKneeboardKeyDown(
    const winrt::guid&,
    const Canvas&,
    const Microsoft::UI::Xaml::Input::KeyRoutedEventArgs&);

  /// False if it can't be edited: a mirror follows its source
  bool BeginEdit(Edit);
  void MoveEdit(Point);
  void ApplyEdit(
    const OpenKneeboard::VRPose&,
    OpenKneeboard::Geometry2D::Size<float>);
  void FinishEdit(bool save);
  /// Before something else happens: keeps what keys did, but not half a drag
  void InterruptEdit();

  void Enqueue(std::function<void(OpenKneeboard::Kneeboards&)>);
  /// Saves it, so that it can be undone. Returns the kneeboard it changed.
  void Change(std::function<winrt::guid(OpenKneeboard::Kneeboards&)>);
  void ChangeVR(const winrt::guid&, std::function<void(VRSettings&)>);
  void Undo();
  void DeleteSelected();
  /// After leaving for another page
  void SelectOnReturn(const winrt::guid&);

  std::string GetSourceName(const OpenKneeboard::ViewSettings&);
  void Announce(const std::string&);
};

}// namespace winrt::OpenKneeboardApp::implementation
namespace winrt::OpenKneeboardApp::factory_implementation {
struct KneeboardLayoutPage : KneeboardLayoutPageT<
                               KneeboardLayoutPage,
                               implementation::KneeboardLayoutPage> {};
}// namespace winrt::OpenKneeboardApp::factory_implementation

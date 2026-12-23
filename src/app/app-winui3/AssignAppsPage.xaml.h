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

#include "AssignAppsPage.g.h"

#include <OpenKneeboard/Events.hpp>
#include <OpenKneeboard/KneeboardApps.hpp>
#include <OpenKneeboard/KneeboardsUndo.hpp>

#include <OpenKneeboard/audited_ptr.hpp>

#include <winrt/Microsoft.UI.Xaml.Navigation.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace OpenKneeboard {
class ITab;
class KneeboardState;
}// namespace OpenKneeboard

namespace winrt::OpenKneeboardApp::implementation {

struct AssignAppsPage : AssignAppsPageT<AssignAppsPage>,
                        OpenKneeboard::EventReceiver {
  using IInspectable = Windows::Foundation::IInspectable;

  AssignAppsPage();
  ~AssignAppsPage();

  static bool Open(
    const Microsoft::UI::Xaml::Controls::Frame&,
    const OpenKneeboard::AssignAppsTarget& = {});

  void OnNavigatedTo(
    const Microsoft::UI::Xaml::Navigation::NavigationEventArgs&);
  void OnNavigatedFrom(
    const Microsoft::UI::Xaml::Navigation::NavigationEventArgs&);

  void OnSizeChanged(
    const IInspectable&,
    const Microsoft::UI::Xaml::SizeChangedEventArgs&);
  void OnPageKeyDown(
    const IInspectable&,
    const Microsoft::UI::Xaml::Input::KeyRoutedEventArgs&);

  void OnUndoClick(const IInspectable&, const IInspectable&);
  void OnDoneClick(const IInspectable&, const IInspectable&);
  OpenKneeboard::fire_and_forget OnAddKneeboardClick(
    IInspectable,
    IInspectable);
  void OnRemoveClick(const IInspectable&, const IInspectable&);

  void OnAppListLoaded(const IInspectable&, const IInspectable&);
  void OnAppSelected(const IInspectable&, const IInspectable&);
  void OnAppDragStarting(
    const IInspectable&,
    const Microsoft::UI::Xaml::Controls::DragItemsStartingEventArgs&);
  void OnDragCompleted(const IInspectable&, const IInspectable&);
  void OnScrollerDragOver(
    const IInspectable&,
    const Microsoft::UI::Xaml::DragEventArgs&);
  void OnScrollerDragLeave(
    const IInspectable&,
    const Microsoft::UI::Xaml::DragEventArgs&);

  /// Another profile is active
  bool IsGone() const;

 private:
  /// A kneeboard, with its apps
  struct Column {
    winrt::guid mID;
    std::string mName;
    Microsoft::UI::Xaml::Controls::Grid mRoot {nullptr};
    Microsoft::UI::Xaml::Controls::ListView mList {nullptr};
    Windows::Foundation::Collections::IObservableVector<IInspectable> mItems {
      nullptr};

    template <class T>
    T Find(const wchar_t* name) const {
      return mRoot.FindName(name).as<T>();
    }
  };
  struct Row {
    winrt::guid mKneeboard;
    int32_t mIndex {};
  };
  struct Drag {
    winrt::guid mApp;
    /// Empty if it's from the list of all apps
    std::optional<winrt::guid> mFrom;
  };
  /// What gets the focus when the change is shown
  struct Focus {
    winrt::guid mKneeboard;
    std::optional<winrt::guid> mApp;
    /// Without an app, or if it's not there
    int32_t mIndex {};
    bool mIsNewKneeboard {};
  };

  winrt::apartment_context mUIThread {};
  OpenKneeboard::audited_ptr<OpenKneeboard::KneeboardState> mKneeboard;
  winrt::guid mProfile;
  OpenKneeboard::AssignAppsTarget mTarget;
  OpenKneeboard::KneeboardsUndo mUndo;

  Windows::Foundation::Collections::IObservableVector<IInspectable> mItems {
    nullptr};
  std::vector<Column> mColumns;
  /// What the pictures show
  std::vector<OpenKneeboard::ViewSettings> mPictures;

  /// The controls are being filled in, not changed by the user
  bool mRefreshing = false;
  bool mHasLeft = false;
  bool mHasSelected = false;
  /// Not saved yet, so refreshing would show the old values
  std::size_t mPendingChanges = 0;
  std::optional<Drag> mDrag;
  /// Runs while a drag is at the left or right edge
  Microsoft::UI::Xaml::DispatcherTimer mScrollTimer;
  double mScrollStep {};
  /// In the scroller
  Windows::Foundation::Point mDragPosition {};
  std::optional<Focus> mFocusNext;

  void Refresh();
  void RefreshColumns(OpenKneeboard::Kneeboards&);
  void RefreshColumn(const Column&, const OpenKneeboard::Kneeboards&);
  void RefreshAddButtons();
  void SelectFirstApp(const OpenKneeboard::Kneeboards&);
  void Arrange();
  void MoveFocus(const Focus&);

  Column MakeColumn(const winrt::guid&);
  const Column* FindColumn(const winrt::guid&) const;
  /// The app on a kneeboard that this is in, or is
  std::optional<Row> FindRow(const IInspectable&) const;
  std::shared_ptr<OpenKneeboard::ITab> GetApp(const IInspectable& item) const;
  std::shared_ptr<OpenKneeboard::ITab> GetApp(const Row&) const;

  void OnListKeyDown(const Microsoft::UI::Xaml::Input::KeyRoutedEventArgs&);
  void BeginDrag(
    const Microsoft::UI::Xaml::Controls::DragItemsStartingEventArgs&,
    std::optional<winrt::guid> from);
  void OnAppDragOver(const Column&, const Microsoft::UI::Xaml::DragEventArgs&);
  void OnAppDropped(const Column&, const Microsoft::UI::Xaml::DragEventArgs&);
  /// The row that a dropped app goes in front of, or the number of rows
  int32_t GetDropIndex(const Column&, double y) const;
  /// Without a column, only the one that the page is for is highlighted
  void ShowDropTarget(const Column*, int32_t index = 0);
  /// There is more to see in the direction of `mScrollStep`
  bool CanScroll();
  void ScrollDuringDrag();

  void Enqueue(std::function<void(OpenKneeboard::Kneeboards&)>);
  /// Saves it, so that it can be undone
  void Change(
    const winrt::guid& kneeboard,
    std::function<void(OpenKneeboard::Kneeboards&)>);
  void Place(
    const winrt::guid& app,
    std::optional<winrt::guid> from,
    const winrt::guid& to,
    std::optional<winrt::guid> before);
  void Remove(const Row&);
  void Clear(const winrt::guid& kneeboard);
  OpenKneeboard::fire_and_forget Rename(
    winrt::guid kneeboard,
    std::string oldName);
  void Undo();
};

}// namespace winrt::OpenKneeboardApp::implementation
namespace winrt::OpenKneeboardApp::factory_implementation {
struct AssignAppsPage
  : AssignAppsPageT<AssignAppsPage, implementation::AssignAppsPage> {};
}// namespace winrt::OpenKneeboardApp::factory_implementation

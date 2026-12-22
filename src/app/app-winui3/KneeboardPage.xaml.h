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

#include "KneeboardPage.g.h"

#include <OpenKneeboard/Events.hpp>
#include <OpenKneeboard/ITab.hpp>
#include <OpenKneeboard/KneeboardApps.hpp>

#include <OpenKneeboard/audited_ptr.hpp>
#include <OpenKneeboard/task.hpp>

#include <winrt/Microsoft.UI.Xaml.Navigation.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace OpenKneeboard {
class KneeboardState;
class KneeboardView;
}// namespace OpenKneeboard

namespace winrt::OpenKneeboardApp::implementation {

struct KneeboardPage : KneeboardPageT<KneeboardPage>,
                       OpenKneeboard::EventReceiver {
  using IInspectable = Windows::Foundation::IInspectable;

  KneeboardPage();
  ~KneeboardPage();

  void OnNavigatedTo(
    const Microsoft::UI::Xaml::Navigation::NavigationEventArgs&);
  void OnNavigatedFrom(
    const Microsoft::UI::Xaml::Navigation::NavigationEventArgs&);

  void OnSizeChanged(
    const IInspectable&,
    const Microsoft::UI::Xaml::SizeChangedEventArgs&);
  OpenKneeboard::fire_and_forget OnRenameClick(IInspectable, IInspectable);
  void OnDeleteClick(const IInspectable&, const IInspectable&);

  void OnDragStarting(const IInspectable&, const IInspectable&);
  void OnDragCompleted(const IInspectable&, const IInspectable&);
  void OnListKeyDown(
    const IInspectable&,
    const Microsoft::UI::Xaml::Input::KeyRoutedEventArgs&);
  void OnShowNowClick(const IInspectable&, const IInspectable&);
  void OnRemoveAppClick(const IInspectable&, const IInspectable&);
  void OnCycleToggled(const IInspectable&, const IInspectable&);

  void OnRecenterClick(const IInspectable&, const IInspectable&);
  void OnShowInVRToggled(const IInspectable&, const IInspectable&);
  void OnZoomToggled(const IInspectable&, const IInspectable&);
  void OnLookAreaChanged(const IInspectable&, const IInspectable&);
  void OnToolbarChanged(const IInspectable&, const IInspectable&);
  void OnMirrorChanged(const IInspectable&, const IInspectable&);
  void OnUndoMirrorClick(const IInspectable&, const IInspectable&);
  void OnMirrorBarClosed(const IInspectable&, const IInspectable&);
  void OnOpensWithChanged(const IInspectable&, const IInspectable&);
  void OnDropDownClosed(const IInspectable&, const IInspectable&);

  /// It was deleted, or another profile is active, even if that has a kneeboard
  /// with the same ID
  bool IsGone() const;

  /// Fields save when they lose the focus, which is too late when the page or
  /// the window closes.
  void SaveEditedText();

 private:
  using VRSettings = OpenKneeboard::IndependentViewVRSettings;

  struct Field {
    Microsoft::UI::Xaml::Controls::NumberBox mBox;
    std::function<std::string(float)> mFormat;
    std::function<std::optional<float>(std::string_view)> mParse;
    std::function<float(const VRSettings&)> mGet;
    std::function<void(VRSettings&, float)> mSet;
  };
  struct Choice {
    winrt::guid mID;
    std::string mLabel;
    bool operator==(const Choice&) const noexcept = default;
  };

  winrt::apartment_context mUIThread {};
  OpenKneeboard::audited_ptr<OpenKneeboard::KneeboardState> mKneeboard;
  winrt::guid mID;
  winrt::guid mProfile;

  std::vector<Field> mFields;
  std::vector<Choice> mMirrorChoices;
  std::vector<Choice> mOpensWithChoices;
  Windows::Foundation::Collections::IObservableVector<IInspectable> mItems {
    nullptr};
  std::shared_ptr<OpenKneeboard::KneeboardView> mView;
  OpenKneeboard::EventHandlerToken mViewEvent;

  /// The controls are being filled in, not changed by the user
  bool mRefreshing = false;
  bool mHasLeft = false;
  bool mIsDragging = false;
  /// Not saved yet, so refreshing would show the old values
  std::size_t mPendingChanges = 0;
  /// Stays on 'Custom' while the numbers happen to match another choice
  bool mCustomLookArea = false;
  /// What turning on the mirror replaced
  std::optional<VRSettings> mBeforeMirror;
  /// The row that had the focus is replaced or removed
  std::optional<uint32_t> mRowToFocus;

  void AddFields();
  void AddField(
    const Microsoft::UI::Xaml::Controls::NumberBox&,
    double step,
    decltype(Field::mFormat),
    decltype(Field::mParse),
    decltype(Field::mGet),
    decltype(Field::mSet));

  void Refresh();
  void RefreshSoon();
  void RefreshApps(const OpenKneeboard::Kneeboards&);
  void RefreshVR(
    const OpenKneeboard::ViewSettings&,
    const std::vector<OpenKneeboard::ViewSettings>&);
  void RefreshOpensWith(const OpenKneeboard::ViewSettings&);

  /// These save the kneeboard's settings, if it's still there and they change
  /// something.
  void Change(std::function<void(OpenKneeboard::Kneeboards&)>);
  void ChangeView(std::function<void(OpenKneeboard::ViewSettings&)>);
  void ChangeVR(std::function<void(VRSettings&)>);
  void Reorder(OpenKneeboard::Guids);

  std::shared_ptr<OpenKneeboard::ITab> GetApp(const IInspectable& row) const;
};

}// namespace winrt::OpenKneeboardApp::implementation
namespace winrt::OpenKneeboardApp::factory_implementation {
struct KneeboardPage
  : KneeboardPageT<KneeboardPage, implementation::KneeboardPage> {};
}// namespace winrt::OpenKneeboardApp::factory_implementation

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

#include "AppUIData.g.h"
#include "AppsPage.g.h"
#include "WithPropertyChangedEvent.h"

#include <OpenKneeboard/Events.hpp>

#include <OpenKneeboard/audited_ptr.hpp>
#include <OpenKneeboard/task.hpp>

#include <memory>
#include <vector>

namespace OpenKneeboard {
class ITab;
class KneeboardState;
}// namespace OpenKneeboard

namespace winrt::OpenKneeboardApp::implementation {

struct AppUIData : AppUIDataT<AppUIData>,
                   OpenKneeboard::WithPropertyChangedEvent {
  struct Data {
    uint64_t mInstanceID {};
    hstring mGlyph;
    hstring mName;
    hstring mType;
    hstring mKneeboards;
    hstring mStatus;
    hstring mProblem;
    hstring mFixLabel;
    hstring mAssignLabel;
    bool mCanShow {};

    bool operator==(const Data&) const noexcept = default;
  };

  AppUIData() = default;
  void Update(const Data&);
  /// Keeps the rows if they're for the same apps, and otherwise the selection
  static void UpdateRows(
    const Microsoft::UI::Xaml::Controls::ListView&,
    const Windows::Foundation::Collections::IObservableVector<
      Windows::Foundation::IInspectable>&,
    const std::vector<Data>&);

  uint64_t InstanceID() const { return mData.mInstanceID; }
  hstring Glyph() const { return mData.mGlyph; }
  hstring Name() const { return mData.mName; }
  hstring Type() const { return mData.mType; }
  hstring Kneeboards() const { return mData.mKneeboards; }
  hstring Status() const { return mData.mStatus; }
  hstring Problem() const { return mData.mProblem; }
  hstring FixLabel() const { return mData.mFixLabel; }
  hstring FixAccessibleName() const;
  hstring AssignLabel() const { return mData.mAssignLabel; }
  bool CanShow() const { return mData.mCanShow; }
  hstring ToString() const;

  static Microsoft::UI::Xaml::Visibility VisibleIfText(const hstring&);
  static hstring ActionName(const hstring& action, const hstring& name);

 private:
  Data mData;
};

struct AppsPage : AppsPageT<AppsPage>, OpenKneeboard::EventReceiver {
  AppsPage();
  ~AppsPage();

  OpenKneeboard::fire_and_forget RestoreDefaults(
    Windows::Foundation::IInspectable,
    Windows::Foundation::IInspectable);
  void OnAddFirstClick(
    const Windows::Foundation::IInspectable&,
    const Windows::Foundation::IInspectable&);
  OpenKneeboard::fire_and_forget FixProblem(
    Windows::Foundation::IInspectable,
    Windows::Foundation::IInspectable);
  void OnAssignClick(
    const Windows::Foundation::IInspectable&,
    const Windows::Foundation::IInspectable&);
  void OnItemClick(
    const Windows::Foundation::IInspectable&,
    const Microsoft::UI::Xaml::Controls::ItemClickEventArgs&);
  void OnDragStarting(
    const Windows::Foundation::IInspectable&,
    const Windows::Foundation::IInspectable&);
  OpenKneeboard::fire_and_forget OnDragCompleted(
    Windows::Foundation::IInspectable,
    Windows::Foundation::IInspectable);
  OpenKneeboard::fire_and_forget OnListKeyDown(
    Windows::Foundation::IInspectable,
    Microsoft::UI::Xaml::Input::KeyRoutedEventArgs);

 private:
  winrt::apartment_context mUIThread {};
  OpenKneeboard::audited_ptr<OpenKneeboard::KneeboardState> mKneeboard;
  Windows::Foundation::Collections::IObservableVector<
    Windows::Foundation::IInspectable>
    mItems {nullptr};
  bool mIsDragging = false;

  void Refresh();
  AppUIData::Data GetData(const std::shared_ptr<OpenKneeboard::ITab>&) const;
};

}// namespace winrt::OpenKneeboardApp::implementation
namespace winrt::OpenKneeboardApp::factory_implementation {
struct AppUIData : AppUIDataT<AppUIData, implementation::AppUIData> {};
struct AppsPage : AppsPageT<AppsPage, implementation::AppsPage> {};
}// namespace winrt::OpenKneeboardApp::factory_implementation

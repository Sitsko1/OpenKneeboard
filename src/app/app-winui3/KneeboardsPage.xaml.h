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

#include "KneeboardsPage.g.h"

#include <OpenKneeboard/Events.hpp>
#include <OpenKneeboard/KneeboardApps.hpp>

#include <OpenKneeboard/audited_ptr.hpp>

#include <winrt/Microsoft.UI.Xaml.Navigation.h>

#include <string>
#include <utility>
#include <vector>

namespace OpenKneeboard {
class KneeboardState;
}// namespace OpenKneeboard

namespace winrt::OpenKneeboardApp::implementation {

struct KneeboardsPage : KneeboardsPageT<KneeboardsPage>,
                        OpenKneeboard::EventReceiver {
  using IInspectable = Windows::Foundation::IInspectable;

  struct DeletedKneeboard {
    /// From just before it was deleted
    OpenKneeboard::Kneeboards mBefore;
    winrt::guid mID;
    std::string mName;
    winrt::guid mProfile;
  };

  KneeboardsPage();
  ~KneeboardsPage();

  /// Until it's undone or closed, or another one is deleted. It only shows
  /// while the same profile is active.
  static void OfferUndo(DeletedKneeboard);

  void OnNavigatedFrom(
    const Microsoft::UI::Xaml::Navigation::NavigationEventArgs&);
  void OnCardsSizeChanged(
    const IInspectable&,
    const Microsoft::UI::Xaml::SizeChangedEventArgs&);
  void OnAddClick(const IInspectable&, const IInspectable&);
  void OnUndoClick(const IInspectable&, const IInspectable&);
  void OnUndoBarClosed(const IInspectable&, const IInspectable&);

 private:
  struct Card {
    winrt::guid mID;
    std::string mName;
    std::string mPosition;
    /// Glyph and name
    std::vector<std::pair<std::string, std::string>> mApps;
    bool operator==(const Card&) const noexcept = default;
  };

  winrt::apartment_context mUIThread {};
  OpenKneeboard::audited_ptr<OpenKneeboard::KneeboardState> mKneeboard;
  std::vector<Card> mCards;
  /// The button that had the focus goes away; this kneeboard's card gets it
  winrt::guid mCardToFocus;

  void Refresh();
  Microsoft::UI::Xaml::Controls::Button MakeCard(const Card&);
  void ArrangeCards(double width);
};

}// namespace winrt::OpenKneeboardApp::implementation
namespace winrt::OpenKneeboardApp::factory_implementation {
struct KneeboardsPage
  : KneeboardsPageT<KneeboardsPage, implementation::KneeboardsPage> {};
}// namespace winrt::OpenKneeboardApp::factory_implementation

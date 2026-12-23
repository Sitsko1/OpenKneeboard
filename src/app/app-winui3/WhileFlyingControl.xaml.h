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

#include "WhileFlyingControl.g.h"

#include <OpenKneeboard/Events.hpp>
#include <OpenKneeboard/UserAction.hpp>

#include <OpenKneeboard/audited_ptr.hpp>

#include <string>

namespace OpenKneeboard {
class KneeboardState;
}// namespace OpenKneeboard

namespace winrt::OpenKneeboardApp::implementation {

/// Every device can have its own; empty if none has
std::string DescribeBindings(
  OpenKneeboard::KneeboardState*,
  OpenKneeboard::UserAction);

struct WhileFlyingControl : WhileFlyingControlT<WhileFlyingControl>,
                            OpenKneeboard::EventReceiver {
  WhileFlyingControl();
  ~WhileFlyingControl();

  OpenKneeboard::fire_and_forget OnButtonClick(
    Windows::Foundation::IInspectable,
    Windows::Foundation::IInspectable);

 private:
  winrt::apartment_context mUIThread {};
  OpenKneeboard::audited_ptr<OpenKneeboard::KneeboardState> mKneeboard;

  void Refresh();
};

}// namespace winrt::OpenKneeboardApp::implementation
namespace winrt::OpenKneeboardApp::factory_implementation {
struct WhileFlyingControl : WhileFlyingControlT<
                              WhileFlyingControl,
                              implementation::WhileFlyingControl> {};
}// namespace winrt::OpenKneeboardApp::factory_implementation

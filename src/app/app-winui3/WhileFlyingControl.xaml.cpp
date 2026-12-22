// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "WhileFlyingControl.xaml.h"
#include "WhileFlyingControl.g.cpp"
// clang-format on

#include "Globals.h"

#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/LaunchURI.hpp>
#include <OpenKneeboard/UserAction.hpp>
#include <OpenKneeboard/UserInputButtonBinding.hpp>
#include <OpenKneeboard/UserInputDevice.hpp>

#include <OpenKneeboard/utf8.hpp>

#include <winrt/Microsoft.UI.Xaml.Automation.h>

#include <format>

using namespace OpenKneeboard;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;

namespace winrt::OpenKneeboardApp::implementation {

namespace {

/// Every device can have its own; empty if none has
std::string DescribeBindings(KneeboardState* kneeboard, UserAction action) {
  std::string ret;
  for (const auto& device: kneeboard->GetInputDevices()) {
    for (const auto& binding: device->GetButtonBindings()) {
      if (binding.GetAction() != action) {
        continue;
      }
      if (!ret.empty()) {
        ret += ", ";
      }
      ret += std::format(
        _("{} ({})"),
        device->GetButtonComboDescription(binding.GetButtonIDs()),
        device->GetName());
    }
  }
  return ret;
}

}// namespace

WhileFlyingControl::WhileFlyingControl() {
  InitializeComponent();
  mKneeboard = gKneeboard.lock();

  const auto refresh = [](auto self) { self->Refresh(); }
    | bind_refs_front(this) | bind_winrt_context(mUIThread);
  AddEventListener(mKneeboard->evInputDevicesChangedEvent, refresh);
  AddEventListener(mKneeboard->evSettingsChangedEvent, refresh);
  this->Refresh();
}

WhileFlyingControl::~WhileFlyingControl() { this->RemoveAllEventListeners(); }

void WhileFlyingControl::Refresh() {
  const auto show = [this](
                      const UserAction action,
                      const hstring& name,
                      const TextBlock& binding,
                      const StackPanel& notSet,
                      const Button& button) {
    const auto text = to_hstring(DescribeBindings(mKneeboard.get(), action));
    const auto isSet = !text.empty();
    binding.Text(text);
    binding.Visibility(isSet ? Visibility::Visible : Visibility::Collapsed);
    notSet.Visibility(isSet ? Visibility::Collapsed : Visibility::Visible);
    button.Content(box_value(isSet ? _(L"Edit") : _(L"Set")));
    Automation::AutomationProperties::SetName(
      button,
      hstring {
        isSet ? std::format(_(L"Edit {}, {}"), name, text)
              : std::format(_(L"Set {}, not set"), name)});
  };
  show(
    UserAction::RECENTER_VR,
    _(L"Recenter"),
    RecenterBinding(),
    RecenterNotSet(),
    RecenterButton());
  show(
    UserAction::NEXT_TAB,
    _(L"Next app"),
    NextAppBinding(),
    NextAppNotSet(),
    NextAppButton());
  show(
    UserAction::PREVIOUS_TAB,
    _(L"Previous app"),
    PreviousAppBinding(),
    PreviousAppNotSet(),
    PreviousAppButton());
}

OpenKneeboard::fire_and_forget WhileFlyingControl::OnButtonClick(
  IInspectable,
  IInspectable) {
  co_await LaunchURI(SpecialURIs::SettingsInput());
}

}// namespace winrt::OpenKneeboardApp::implementation

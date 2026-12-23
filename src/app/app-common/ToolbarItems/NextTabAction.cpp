// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/AppSettings.hpp>
#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/KneeboardView.hpp>
#include <OpenKneeboard/NextTabAction.hpp>

namespace OpenKneeboard {

NextTabAction::NextTabAction(
  KneeboardState* kneeboardState,
  const std::shared_ptr<KneeboardView>& kneeboardView)
  : ToolbarAction("\uE74B", _("Next app")),
    mKneeboardState(kneeboardState),
    mKneeboardView(kneeboardView) {
  AddEventListener(
    kneeboardView->evCurrentTabChangedEvent, this->evStateChangedEvent);
  AddEventListener(
    kneeboardView->evTabsChangedEvent, this->evStateChangedEvent);
  AddEventListener(
    kneeboardState->evSettingsChangedEvent, this->evStateChangedEvent);
}

NextTabAction::~NextTabAction() { this->RemoveAllEventListeners(); }

bool NextTabAction::IsEnabled() const {
  auto kbv = mKneeboardView.lock();
  if (!kbv) {
    return false;
  }
  const auto count = kbv->GetRootTabs().size();

  if (count < 2) {
    return false;
  }

  if (mKneeboardState->GetUISettings().mLoopTabs) {
    return true;
  }

  return (kbv->GetTabIndex() + 1) < count;
}

task<void> NextTabAction::Execute() {
  auto kbv = mKneeboardView.lock();
  if (kbv) {
    kbv->NextTab();
  }
  co_return;
}

}// namespace OpenKneeboard

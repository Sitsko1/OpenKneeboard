// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/ITab.hpp>
#include <OpenKneeboard/KneeboardView.hpp>
#include <OpenKneeboard/SwitchTabAction.hpp>
#include <OpenKneeboard/SwitchTabFlyout.hpp>
#include <OpenKneeboard/TabView.hpp>

namespace OpenKneeboard {

SwitchTabFlyout::SwitchTabFlyout(
  const std::shared_ptr<KneeboardView>& kneeboardView)
  : mKneeboardView(kneeboardView) {
  AddEventListener(
    kneeboardView->evTabsChangedEvent, this->evStateChangedEvent);
}

SwitchTabFlyout::~SwitchTabFlyout() { RemoveAllEventListeners(); }

std::string_view SwitchTabFlyout::GetGlyph() const { return {}; }
std::string_view SwitchTabFlyout::GetLabel() const { return _("Switch tab"); }

bool SwitchTabFlyout::IsEnabled() const { return true; }

std::vector<std::shared_ptr<IToolbarItem>> SwitchTabFlyout::GetSubItems()
  const {
  std::vector<std::shared_ptr<IToolbarItem>> ret;
  auto kbv = mKneeboardView.lock();
  if (!kbv) {
    return ret;
  }

  for (const auto& tab: kbv->GetRootTabs()) {
    ret.push_back(std::make_shared<SwitchTabAction>(kbv, tab));
  }
  return ret;
}

}// namespace OpenKneeboard

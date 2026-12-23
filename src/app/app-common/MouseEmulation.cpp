// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/MouseEmulation.hpp>

#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace OpenKneeboard {

std::vector<MouseEmulation::Event> MouseEmulation::Next(const CursorEvent& ev) {
  using enum Event::Kind;
  static constexpr std::array Buttons {
    Button::Left, Button::Right, Button::Middle};

  uint32_t held {};
  if (ev.HavePrimaryButton()) {
    held |= std::to_underlying(Button::Left);
  }
  if (ev.HaveSecondaryButton()) {
    held |= std::to_underlying(Button::Right);
  }
  if (ev.HaveMouseData(Button::Middle)) {
    held |= std::to_underlying(Button::Middle);
  }

  // Away from the page, the event usually doesn't say which buttons are down.
  // ponytail: so a finger that slid off the page and was lifted there loses its
  // next tap, as it doesn't hover first. The UI layers would have to pass the
  // buttons on to avoid that.
  if (ev.mTouchState != CursorTouchState::NotNearSurface) {
    mIgnored &= held;
  }

  std::vector<Event> ret;

  constexpr auto epsilon = std::numeric_limits<float>::epsilon();
  if (ev.mX < epsilon || ev.mY < epsilon) {
    if (!std::exchange(mIsHovered, false)) {
      return ret;
    }
    // Or the page is stuck in a drag. Outside, so that it isn't a click.
    for (const auto button: Buttons) {
      const auto bit = std::to_underlying(button);
      if (mPressed & bit) {
        mPressed &= ~bit;
        mIgnored |= bit;
        ret.push_back({Up, -1, -1, mPressed, button});
      }
    }
    if (ev.mTouchState != CursorTouchState::NotNearSurface) {
      mIgnored &= held;
    }
    ret.push_back({Leave, -1, -1});
    return ret;
  }
  mIsHovered = true;

  const auto x = static_cast<int>(std::lround(ev.mX));
  const auto y = static_cast<int>(std::lround(ev.mY));
  const auto pressed = held & ~mIgnored;
  const auto changed = pressed ^ std::exchange(mPressed, pressed);

  for (const auto button: Buttons) {
    const auto bit = std::to_underlying(button);
    if (changed & bit) {
      ret.push_back({(pressed & bit) ? Down : Up, x, y, pressed, button});
    }
  }
  if (ev.mWheelDeltaY) {
    ret.push_back({Wheel, x, y, pressed, {}, ev.mWheelDeltaY});
  }
  if (ret.empty()) {
    ret.push_back({Move, x, y, pressed});
  }
  return ret;
}

}// namespace OpenKneeboard

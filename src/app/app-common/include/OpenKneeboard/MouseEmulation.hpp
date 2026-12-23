// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <OpenKneeboard/CursorEvent.hpp>

#include <cstdint>
#include <vector>

namespace OpenKneeboard {

/// Turns cursor events into what a web page's mouse does.
class MouseEmulation final {
 public:
  using Button = CursorEvent::MouseButtonsMask;

  struct Event {
    enum class Kind { Move, Leave, Down, Up, Wheel };
    Kind mKind {};
    int mX {}, mY {};
    /// The `Button`s that are down afterward
    uint32_t mHeld {};
    /// Only for `Down` and `Up`
    Button mButton {};
    /// Only for `Wheel`, as in `CursorEvent`
    int16_t mWheelDeltaY {};

    bool operator==(const Event&) const noexcept = default;
  };

  [[nodiscard]]
  std::vector<Event> Next(const CursorEvent&);

 private:
  bool mIsHovered {false};
  // What the page believes is down
  uint32_t mPressed {};
  // Down since before the cursor left the page, which was told they're up
  uint32_t mIgnored {};
};

}// namespace OpenKneeboard

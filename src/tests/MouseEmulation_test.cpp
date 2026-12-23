// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/MouseEmulation.hpp>

#include <gtest/gtest.h>

#include <utility>

using namespace OpenKneeboard;

namespace {

using Event = MouseEmulation::Event;
using Events = std::vector<Event>;
using Button = MouseEmulation::Button;
using enum MouseEmulation::Event::Kind;

constexpr auto Left = std::to_underlying(Button::Left);
constexpr auto Right = std::to_underlying(Button::Right);
constexpr auto Middle = std::to_underlying(Button::Middle);

CursorEvent At(float x, float y, uint32_t buttons = 0, int16_t wheel = 0) {
  return {
    .mSource = CursorSource::WindowPointer,
    .mTouchState = buttons ? CursorTouchState::TouchingSurface
                           : CursorTouchState::NearSurface,
    .mX = x,
    .mY = y,
    .mButtons = buttons,
    .mWheelDeltaY = wheel,
  };
}

}// namespace

TEST(MouseEmulation, Click) {
  MouseEmulation mouse;
  EXPECT_EQ(mouse.Next(At(10, 20)), (Events {{Move, 10, 20}}));
  EXPECT_EQ(
    mouse.Next(At(10, 20, Left)),
    (Events {{Down, 10, 20, Left, Button::Left}}));
  EXPECT_EQ(mouse.Next(At(10, 20)), (Events {{Up, 10, 20, 0, Button::Left}}));
}

TEST(MouseEmulation, DragInsideThePage) {
  MouseEmulation mouse;
  std::ignore = mouse.Next(At(10, 20, Left));
  EXPECT_EQ(mouse.Next(At(30, 40, Left)), (Events {{Move, 30, 40, Left}}));
  EXPECT_EQ(mouse.Next(At(30, 40)), (Events {{Up, 30, 40, 0, Button::Left}}));
}

TEST(MouseEmulation, SeveralButtons) {
  MouseEmulation mouse;
  EXPECT_EQ(
    mouse.Next(At(1, 2, Left | Right)),
    (Events {
      {Down, 1, 2, Left | Right, Button::Left},
      {Down, 1, 2, Left | Right, Button::Right},
    }));
  EXPECT_EQ(
    mouse.Next(At(1, 2, Middle)),
    (Events {
      {Up, 1, 2, Middle, Button::Left},
      {Up, 1, 2, Middle, Button::Right},
      {Down, 1, 2, Middle, Button::Middle},
    }));
}

TEST(MouseEmulation, Wheel) {
  MouseEmulation mouse;
  EXPECT_EQ(
    mouse.Next(At(1, 2, Left, 120)),
    (Events {
      {Down, 1, 2, Left, Button::Left},
      {Wheel, 1, 2, Left, {}, 120},
    }));
}

TEST(MouseEmulation, LeavingWithoutAButton) {
  MouseEmulation mouse;
  EXPECT_EQ(mouse.Next({}), Events {});
  std::ignore = mouse.Next(At(10, 20));
  EXPECT_EQ(mouse.Next({}), (Events {{Leave, -1, -1}}));
  EXPECT_EQ(mouse.Next({}), Events {});
}

TEST(MouseEmulation, LeavingReleasesEveryButton) {
  MouseEmulation mouse;
  std::ignore = mouse.Next(At(10, 20, Left | Right));
  EXPECT_EQ(
    mouse.Next({}),
    (Events {
      {Up, -1, -1, Right, Button::Left},
      {Up, -1, -1, 0, Button::Right},
      {Leave, -1, -1},
    }));
}

TEST(MouseEmulation, TheEdgeIsOutside) {
  MouseEmulation mouse;
  std::ignore = mouse.Next(At(10, 20, Left));
  EXPECT_EQ(
    mouse.Next(At(0, 20, Left)),
    (Events {{Up, -1, -1, 0, Button::Left}, {Leave, -1, -1}}));
}

TEST(MouseEmulation, ReturningWithTheButtonDownIsNoPress) {
  for (const auto& outside: {CursorEvent {}, At(0, 20, Left)}) {
    MouseEmulation mouse;
    std::ignore = mouse.Next(At(10, 20, Left));
    std::ignore = mouse.Next(outside);
    EXPECT_EQ(mouse.Next(At(10, 20, Left)), (Events {{Move, 10, 20}}));
    // Another button still works
    EXPECT_EQ(
      mouse.Next(At(10, 20, Left | Right)),
      (Events {{Down, 10, 20, Right, Button::Right}}));
    EXPECT_EQ(
      mouse.Next(At(10, 20, Left)), (Events {{Up, 10, 20, 0, Button::Right}}));
    // The page was already told about this release
    EXPECT_EQ(mouse.Next(At(10, 20)), (Events {{Move, 10, 20}}));
    EXPECT_EQ(
      mouse.Next(At(10, 20, Left)),
      (Events {{Down, 10, 20, Left, Button::Left}}));
  }
}

TEST(MouseEmulation, LeavingTwiceWithTheButtonDown) {
  MouseEmulation mouse;
  std::ignore = mouse.Next(At(10, 20, Left));
  std::ignore = mouse.Next({});
  std::ignore = mouse.Next(At(10, 20, Left));
  EXPECT_EQ(mouse.Next({}), (Events {{Leave, -1, -1}}));
  EXPECT_EQ(mouse.Next(At(10, 20, Left)), (Events {{Move, 10, 20}}));
}

TEST(MouseEmulation, ReleasedOutside) {
  MouseEmulation mouse;
  std::ignore = mouse.Next(At(10, 20, Left));
  std::ignore = mouse.Next({});
  EXPECT_EQ(mouse.Next(At(10, 20)), (Events {{Move, 10, 20}}));
  EXPECT_EQ(
    mouse.Next(At(10, 20, Left)),
    (Events {{Down, 10, 20, Left, Button::Left}}));
}

TEST(MouseEmulation, ReleasedAtTheEdge) {
  MouseEmulation mouse;
  std::ignore = mouse.Next(At(10, 20, Left));
  std::ignore = mouse.Next(At(0, 20, Left));
  EXPECT_EQ(mouse.Next(At(0, 20)), Events {});
  EXPECT_EQ(
    mouse.Next(At(10, 20, Left)),
    (Events {{Down, 10, 20, Left, Button::Left}}));
}

TEST(MouseEmulation, TouchStartsWithAPress) {
  MouseEmulation mouse;
  EXPECT_EQ(
    mouse.Next(At(10, 20, Left)),
    (Events {{Down, 10, 20, Left, Button::Left}}));
  EXPECT_EQ(mouse.Next(At(10, 20)), (Events {{Up, 10, 20, 0, Button::Left}}));
  EXPECT_EQ(mouse.Next({}), (Events {{Leave, -1, -1}}));
  EXPECT_EQ(
    mouse.Next(At(30, 40, Left)),
    (Events {{Down, 30, 40, Left, Button::Left}}));
}

TEST(MouseEmulation, TabletButtons) {
  MouseEmulation mouse;
  // The pen's tip and its second barrel button
  EXPECT_EQ(
    mouse.Next({
      .mTouchState = CursorTouchState::TouchingSurface,
      .mX = 1,
      .mY = 2,
      .mButtons = 0b101,
    }),
    (Events {
      {Down, 1, 2, Left | Right, Button::Left},
      {Down, 1, 2, Left | Right, Button::Right},
    }));
}

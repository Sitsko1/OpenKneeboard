// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.

// `StartupEvents` lives in PluginDcsEvents.cpp: PluginRuntime.hpp needs the
// app's event and task headers, which this test binary does not build with.
#include <OpenKneeboard/PluginDcsEvents.hpp>

#include <gtest/gtest.h>

using namespace OpenKneeboard;

// Review Focus 2: a back end started mid-mission gets the latest value of
// each event, in first-seen order.
TEST(PluginRuntime, StartupEventsReplayLatest) {
  PluginDcsEventCache cache;
  cache.Remember({"Route", "r1"});
  cache.Remember({"Aircraft", "a"});
  cache.Remember({"Route", "r2"});

  const std::vector<PluginDcsEvent> expected {
    {"Route", "r2"}, {"Aircraft", "a"}};
  EXPECT_EQ(StartupEvents(cache), expected);
}

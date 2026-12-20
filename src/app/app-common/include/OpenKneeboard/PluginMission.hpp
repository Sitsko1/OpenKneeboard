// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <chrono>
#include <string_view>

namespace OpenKneeboard {

// Decides, from DCS API events and an injected time, when a mission starts,
// restarts or ends. Pure state: never reads the clock.
class PluginMission {
 public:
  using Clock = std::chrono::steady_clock;
  static constexpr auto SilenceTimeout = std::chrono::seconds(30);

  enum class Change { None, Started, Restarted, Ended };

  // `apiName` is the full API name, e.g. "dcs/SimulationStart"; `value` is
  // its JSON payload.
  Change OnAPIEvent(
    std::string_view apiName,
    std::string_view value,
    Clock::time_point now);
  Change OnTick(Clock::time_point now);
  bool IsRunning() const noexcept { return mRunning; }

 private:
  Change Begin();

  bool mRunning {false};
  bool mPaused {false};
  // After SimulationStop: a MissionTime is a trailing frame, not a mission,
  // until the next SimulationStart or `SilenceTimeout` without DCS events.
  bool mStopped {false};
  Clock::time_point mLastSeen {};
};

}// namespace OpenKneeboard

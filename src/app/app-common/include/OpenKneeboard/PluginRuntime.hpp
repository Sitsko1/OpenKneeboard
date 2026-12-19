// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <OpenKneeboard/APIEvent.hpp>
#include <OpenKneeboard/Events.hpp>
#include <OpenKneeboard/PluginDcsEvents.hpp>
#include <OpenKneeboard/PluginMission.hpp>

#include <OpenKneeboard/task.hpp>

#include <shims/winrt/base.h>

#include <winrt/Microsoft.UI.Dispatching.h>

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

struct okb_plugin_host;

namespace OpenKneeboard {

class KneeboardState;
struct Plugin;
#ifdef _WIN64
class PluginBackend;
#endif

// Runs plugin back ends while a DCS mission runs, feeds them DCS events, and
// reports each plugin's state. Everything but `PluginBackend` work runs on the
// UI thread.
class PluginRuntime final : private EventReceiver,
                            public std::enable_shared_from_this<PluginRuntime> {
 public:
  enum class State { None, NotRunning, ApprovalNeeded, Running, Stopped };
  struct Status {
    State mState {State::None};
    std::string mStoppedReason;

    bool operator==(const Status&) const noexcept = default;
  };

  static std::shared_ptr<PluginRuntime> Create(KneeboardState*);

  task<void> DisposeAsync();// stops every back end (reason appExit)
  Status GetStatus(std::string_view pluginID) const;
  void Reschedule();// after approvals, plugins or tabs change
  void OnTabReloaded(std::string_view pluginID);// clears a fault stop

  Event<std::string> evStatusChanged;// plugin ID

 private:
  explicit PluginRuntime(KneeboardState*);
  void OnAPIEvent(const APIEvent&);
  void OnMissionChange(PluginMission::Change);
  task<void> RunTicks(std::stop_token);
  void SetStatus(const std::string& pluginID, Status);

  KneeboardState* mKneeboard {nullptr};
  winrt::apartment_context mUIThread;
  winrt::Microsoft::UI::Dispatching::DispatcherQueue mUIQueue {nullptr};

  PluginMission mMission;
  PluginDcsEventCache mCache;
  // Plugins stopped by a fault this mission, with the fault message.
  std::map<std::string, std::string, std::less<>> mStoppedThisMission;
  std::map<std::string, Status, std::less<>> mStatuses;

  std::stop_source mStopTicks;
  std::optional<task<void>> mTicks;
  bool mDisposed {false};

#ifdef _WIN64
  struct Backend {
    std::string mPluginID;
    std::shared_ptr<PluginBackend> mHandle;
    bool mSimDcsRead {false};
    // Set once the runtime has asked it to stop: `missionEnded`, `removed`
    // or `appExit`. Unset when `mStopped` arrives means a fault.
    std::optional<std::string> mStopReason;
  };
  // Keyed by a runtime-wide counter; kept until `mStopped` arrives.
  std::map<uint64_t, Backend> mBackends;
  uint64_t mNextBackendKey {1};
  std::shared_ptr<okb_plugin_host> mHost;

  Backend* FindRunning(std::string_view pluginID);
  // Running or still stopping.
  bool HasBackend(std::string_view pluginID) const;
  void StartBackend(const Plugin&);
  void StopBackend(Backend&, std::string reason);
  void OnBackendStopped(uint64_t key, int32_t reason, std::string message);
#endif
};

}// namespace OpenKneeboard

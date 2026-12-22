// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <OpenKneeboard/APIEvent.hpp>
#include <OpenKneeboard/Events.hpp>
#include <OpenKneeboard/PluginBackendReply.hpp>
#include <OpenKneeboard/PluginDcsEvents.hpp>
#include <OpenKneeboard/PluginMission.hpp>

#include <OpenKneeboard/task.hpp>

#include <shims/winrt/base.h>

#include <winrt/Microsoft.UI.Dispatching.h>

#include <wil/resource.h>

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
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
  void Reschedule();// after approvals, plugins, tabs or kneeboards change
  void OnTabReloaded(std::string_view pluginID);// clears a fault stop

  Event<std::string> evStatusChanged;// plugin ID

  // A plugin tab's browser, which gets `pluginBackend*` events.
  struct PageSink {
    std::function<void(std::string_view name, const nlohmann::json& detail)>
      mSendEvent;
  };
  void RegisterPage(std::string_view pluginID, uint64_t browserID, PageSink);
  void UnregisterPage(uint64_t browserID);
  // Not stopping; a new page document asks this to get `pluginBackendStarted`.
  bool IsBackendRunning(std::string_view pluginID);
  // The plugin's reply, or "not running", "busy", "plugin stopped", the
  // plugin's own error, or "plugin returned invalid JSON".
  task<std::expected<nlohmann::json, std::string>> SendToBackend(
    std::string_view pluginID,
    uint64_t browserID,
    nlohmann::json message);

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

  struct Page {
    std::string mPluginID;
    PageSink mSink;
  };
  std::map<uint64_t, Page> mPages;// keyed by browser ID
  void SendPageEvent(
    std::string_view pluginID,
    std::string_view name,
    const nlohmann::json& detail);

  // Signaled once `mResult` is set.
  struct PendingRequest {
    wil::unique_event mDone {wil::EventOptions::ManualReset};
    std::expected<nlohmann::json, std::string> mResult;
  };
  struct Pending {
    uint64_t mBackendKey {};
    std::shared_ptr<PendingRequest> mRequest;
  };
  // Keyed by a runtime-wide request ID, never reused. Each is resolved once,
  // by whichever of its reply, `mStopped` or `DisposeAsync` comes first.
  std::map<uint64_t, Pending> mPending;
  uint64_t mNextRequestID {1};
  void Resolve(uint64_t requestID, std::expected<nlohmann::json, std::string>);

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
  // Set by `OnBackendStopped` once disposing and `mBackends` is empty.
  wil::unique_event mBackendsGone {wil::EventOptions::ManualReset};
  static constexpr auto BackendStopTimeout = std::chrono::seconds(3);
  std::shared_ptr<okb_plugin_host> mHost;

  Backend* FindRunning(std::string_view pluginID);
  // Running or still stopping.
  bool HasBackend(std::string_view pluginID) const;
  void StartBackend(const Plugin&);
  void StopBackend(Backend&, std::string reason);
  void OnBackendStopped(uint64_t key, int32_t reason, std::string message);
  void PushPages(std::string_view pluginID);
  void OnBackendMessage(
    uint64_t key,
    std::optional<uint64_t> browserID,
    std::string message);
#endif
};

}// namespace OpenKneeboard

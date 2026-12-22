// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/Filesystem.hpp>
#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/Plugin.hpp>
#include <OpenKneeboard/PluginRuntime.hpp>
#include <OpenKneeboard/PluginSchedule.hpp>
#include <OpenKneeboard/PluginStore.hpp>
#include <OpenKneeboard/PluginTab.hpp>
#include <OpenKneeboard/TabsList.hpp>

#include <OpenKneeboard/dprint.hpp>
#include <OpenKneeboard/task/resume_after.hpp>
#include <OpenKneeboard/task/resume_on_signal.hpp>
#include <OpenKneeboard/utf8.hpp>

#include <chrono>
#include <ranges>
#include <set>

#ifdef _WIN64
#include <OpenKneeboard/PluginBackend.hpp>

#include <okb_plugin_ffi.h>
#endif

namespace OpenKneeboard {

std::shared_ptr<PluginRuntime> PluginRuntime::Create(KneeboardState* kbs) {
  return std::shared_ptr<PluginRuntime>(new PluginRuntime(kbs));
}

PluginRuntime::PluginRuntime(KneeboardState* kbs)
  : mKneeboard(kbs),
    mUIQueue(
      winrt::Microsoft::UI::Dispatching::DispatcherQueue::
        GetForCurrentThread()) {
  AddEventListener(
    kbs->evAPIEvent, [this](const APIEvent& ev) { this->OnAPIEvent(ev); });
  AddEventListener(
    kbs->evCurrentProfileChangedEvent, [this]() { this->Reschedule(); });
  AddEventListener(
    kbs->GetPluginStore()->evTabTypesChanged, [this]() { this->Reschedule(); });
  // `evTabsChangedEvent`: `KneeboardState` forwards it, as the tabs list is
  // created after this runtime (plugin tabs need the runtime to load).
  mTicks = RunTicks(mStopTicks.get_token());
}

task<void> PluginRuntime::DisposeAsync() {
  if (mDisposed) {
    co_return;
  }
  mDisposed = true;
  RemoveAllEventListeners();
#ifdef _WIN64
  for (auto& backend: mBackends | std::views::values) {
    if (!backend.mStopReason) {
      StopBackend(backend, "appExit");
    }
  }
  // Give `stop()` time to flush plugin storage (spec 5.3). The UI thread
  // stays free: it runs the `stopped` callbacks that empty `mBackends`.
  if (!mBackends.empty()) {
    const auto stopped =
      co_await resume_on_signal(mBackendsGone.get(), {}, BackendStopTimeout);
    co_await mUIThread;
    if (!stopped) {
      dprint.Warning(
        "{} plugin back end(s) still stopping at exit; not waiting",
        mBackends.size());
    }
  }
#endif
  // Their replies may still come, but nothing waits for them now.
  const auto pending =
    mPending | std::views::keys | std::ranges::to<std::vector<uint64_t>>();
  for (const auto id: pending) {
    Resolve(id, std::unexpected {std::string {"plugin stopped"}});
  }
  // Drops each page's `CefRefPtr<CefBrowser>` before CEF shuts down.
  mPages.clear();
  mStopTicks.request_stop();
  co_await std::move(mTicks).value();
}

void PluginRuntime::RegisterPage(
  std::string_view pluginID,
  uint64_t browserID,
  PageSink sink) {
  mPages.insert_or_assign(
    browserID, Page {std::string {pluginID}, std::move(sink)});
#ifdef _WIN64
  PushPages(pluginID);
#endif
}

bool PluginRuntime::IsBackendRunning(
  [[maybe_unused]] std::string_view pluginID) {
#ifdef _WIN64
  return FindRunning(pluginID) != nullptr;
#else
  return false;
#endif
}

void PluginRuntime::UnregisterPage(uint64_t browserID) {
  const auto it = mPages.find(browserID);
  if (it == mPages.end()) {
    return;
  }
  const auto pluginID = std::move(it->second.mPluginID);
  mPages.erase(it);
#ifdef _WIN64
  PushPages(pluginID);
#endif
}

task<std::expected<nlohmann::json, std::string>> PluginRuntime::SendToBackend(
  [[maybe_unused]] std::string_view pluginID,
  [[maybe_unused]] uint64_t browserID,
  [[maybe_unused]] nlohmann::json message) {
#ifdef _WIN64
  std::shared_ptr<PendingRequest> request;
  for (auto& [key, backend]: mBackends) {
    if (backend.mPluginID != pluginID || backend.mStopReason) {
      continue;
    }
    const auto id = mNextRequestID++;
    request = std::make_shared<PendingRequest>();
    mPending.emplace(id, Pending {key, request});
    backend.mHandle->PageMessage(
      browserID,
      id,
      message.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
    break;
  }
  if (!request) {
    co_return std::unexpected {std::string {"not running"}};
  }
  co_await resume_on_signal(request->mDone.get());
  co_return std::move(request->mResult);
#else
  co_return std::unexpected {std::string {"not running"}};
#endif
}

void PluginRuntime::Resolve(
  uint64_t requestID,
  std::expected<nlohmann::json, std::string> result) {
  const auto it = mPending.find(requestID);
  if (it == mPending.end()) {
    return;// already resolved: a reply after `mStopped` or `DisposeAsync`
  }
  const auto request = std::move(it->second.mRequest);
  mPending.erase(it);
  request->mResult = std::move(result);
  request->mDone.SetEvent();
}

void PluginRuntime::SendPageEvent(
  std::string_view pluginID,
  std::string_view name,
  const nlohmann::json& detail) {
  for (auto& page: mPages | std::views::values) {
    if (page.mPluginID == pluginID) {
      page.mSink.mSendEvent(name, detail);
    }
  }
}

PluginRuntime::Status PluginRuntime::GetStatus(
  std::string_view pluginID) const {
  const auto it = mStatuses.find(pluginID);
  return it == mStatuses.end() ? Status {} : it->second;
}

void PluginRuntime::OnTabReloaded(std::string_view pluginID) {
  if (
    const auto it = mStoppedThisMission.find(pluginID);
    it != mStoppedThisMission.end()) {
    mStoppedThisMission.erase(it);
  }
#ifdef _WIN64
  // Restart it, so a reloaded tab gets the installed component; the new
  // instance starts once this one has stopped.
  if (const auto backend = FindRunning(pluginID)) {
    StopBackend(*backend, "removed");
  }
#endif
  Reschedule();
}

void PluginRuntime::OnAPIEvent(const APIEvent& ev) {
  // Mission changes first, so a back end started now replays the cache and
  // then gets this event live, not twice.
  OnMissionChange(
    mMission.OnAPIEvent(ev.name, ev.value, PluginMission::Clock::now()));

  const auto event = ToPluginDcsEvent(ev.name, ev.value);
  if (!event) {
    return;
  }
  mCache.Remember(*event);
#ifdef _WIN64
  for (auto& backend: mBackends | std::views::values) {
    // The host also drops it without `SimDcsRead`.
    if (!backend.mStopReason && backend.mSimDcsRead) {
      backend.mHandle->DcsEvent(*event);
    }
  }
#endif
}

void PluginRuntime::OnMissionChange(PluginMission::Change change) {
  using enum PluginMission::Change;
  switch (change) {
    case None:
      return;
    case Started:
      break;
    case Restarted:
      // A new mission. The cache is kept: the hook sends the new mission's
      // Mission/Terrain/Aircraft/Bullseye before SimulationStart.
      mStoppedThisMission.clear();
#ifdef _WIN64
      for (auto& backend: mBackends | std::views::values) {
        if (!backend.mStopReason) {
          StopBackend(backend, "missionEnded");
        }
      }
#endif
      break;
    case Ended:
      mCache.Clear();
      mStoppedThisMission.clear();
      break;
  }
  Reschedule();
}

task<void> PluginRuntime::RunTicks(std::stop_token stop) {
  while (co_await resume_after(std::chrono::seconds(1), stop)) {
    co_await mUIThread;
    if (stop.stop_requested()) {
      co_return;
    }
    OnMissionChange(mMission.OnTick(PluginMission::Clock::now()));
  }
}

void PluginRuntime::Reschedule() {
  if (mDisposed) {
    return;
  }
  const auto installed = mKneeboard->GetPluginStore()->GetPlugins();
#ifdef _WIN64
  std::set<std::string> activeTabTypeIDs;
  if (const auto tabs = mKneeboard->GetTabsList()) {
    const auto all = tabs->GetTabs();
    const auto onKneeboards = GetAppsOnKneeboards(
      mKneeboard->GetKneeboards(),
      all | std::views::transform(&ITab::GetPersistentID)
        | std::ranges::to<Guids>());
    for (auto&& tab: all) {
      const auto pluginTab = std::dynamic_pointer_cast<PluginTab>(tab);
      if (pluginTab && onKneeboards.contains(tab->GetPersistentID())) {
        activeTabTypeIDs.insert(pluginTab->GetPluginTabTypeID());
      }
    }
  }
  const auto schedule = SchedulePluginBackends(
    installed,
    activeTabTypeIDs,
    mKneeboard->GetAppSettings().mPluginApprovals,
    mMission.IsRunning(),
    mStoppedThisMission | std::views::keys
      | std::ranges::to<std::set<std::string>>());

  for (auto& backend: mBackends | std::views::values) {
    if (!backend.mStopReason && !schedule.mRun.contains(backend.mPluginID)) {
      StopBackend(backend, mMission.IsRunning() ? "removed" : "missionEnded");
    }
  }
  // Never two instances at once: one still stopping holds the data directory.
  // Its `mStopped` reschedules, which starts the new one.
  for (const auto& plugin: installed) {
    if (schedule.mRun.contains(plugin.mID) && !HasBackend(plugin.mID)) {
      StartBackend(plugin);
    }
  }
#endif

  std::set<std::string> current;
  for (const auto& plugin: installed) {
    if (!plugin.HasComponent()) {
      continue;
    }
    current.insert(plugin.mID);
    // 32-bit: never runs, so no approval banner either.
    Status status {State::NotRunning};
#ifdef _WIN64
    if (schedule.mApprovalNeeded.contains(plugin.mID)) {
      status = {State::ApprovalNeeded};
    } else if (
      const auto it = mStoppedThisMission.find(plugin.mID);
      it != mStoppedThisMission.end()) {
      status = {State::Stopped, it->second};
    } else if (FindRunning(plugin.mID)) {
      status = {State::Running};
    }
#endif
    SetStatus(plugin.mID, status);
  }
  const auto gone = mStatuses | std::views::keys
    | std::views::filter([&](const auto& id) { return !current.contains(id); })
    | std::ranges::to<std::vector<std::string>>();
  for (const auto& id: gone) {
    SetStatus(id, {});
  }
}

void PluginRuntime::SetStatus(const std::string& pluginID, Status status) {
  if (GetStatus(pluginID) == status) {
    return;
  }
  if (status.mState == State::None) {
    mStatuses.erase(pluginID);
  } else {
    mStatuses.insert_or_assign(pluginID, std::move(status));
  }
  evStatusChanged.Emit(pluginID);
}

#ifdef _WIN64
PluginRuntime::Backend* PluginRuntime::FindRunning(std::string_view pluginID) {
  for (auto& backend: mBackends | std::views::values) {
    if (backend.mPluginID == pluginID && !backend.mStopReason) {
      return &backend;
    }
  }
  return nullptr;
}

bool PluginRuntime::HasBackend(std::string_view pluginID) const {
  return std::ranges::contains(
    mBackends | std::views::values, pluginID, &Backend::mPluginID);
}

void PluginRuntime::StartBackend(const Plugin& plugin) {
  if (!mHost) {
    mHost = {okb_plugin_host_create(), &okb_plugin_host_destroy};
    if (!mHost) {
      dprint.Error("Couldn't create the plugin host");
      return;
    }
  }

  const auto key = mNextBackendKey++;
  PluginBackend::Spec spec {
    .mID = plugin.mID,
    .mWasm = plugin.mJSONPath.parent_path() / plugin.mComponent->mPath,
    .mDataDir = Filesystem::GetPluginDataDirectory() / plugin.GetIDHash(),
    .mPermissionsJSON = ToHostPermissionsJSON(plugin.mPermissions).dump(),
  };
  // Thread-safe and non-blocking. Holding `host` keeps the plugin host alive
  // until every back end that uses it has gone.
  auto post = [queue = mUIQueue, host = mHost](std::function<void()> fn) {
    (void)host;
    queue.TryEnqueue([fn = std::move(fn)]() { fn(); });
  };
  // Every callback runs on the UI thread, through `post`.
  const std::weak_ptr<PluginRuntime> weak = weak_from_this();
  PluginBackend::Callbacks callbacks {
    .mPostToPage =
      [weak, key](uint64_t page, std::string message) {
        if (const auto self = weak.lock()) {
          self->OnBackendMessage(key, page, std::move(message));
        }
      },
    .mPostToAllPages =
      [weak, key](std::string message) {
        if (const auto self = weak.lock()) {
          self->OnBackendMessage(key, std::nullopt, std::move(message));
        }
      },
    // Can still arrive after `mStopped`; `Resolve` ignores those.
    .mReply =
      [weak](uint64_t request, std::expected<std::string, std::string> reply) {
        if (const auto self = weak.lock()) {
          self->Resolve(request, ParseBackendReply(std::move(reply)));
        }
      },
    .mStopped =
      [weak, key](int32_t reason, std::string message) {
        if (const auto self = weak.lock()) {
          self->OnBackendStopped(key, reason, std::move(message));
        }
      },
  };

  auto handle = PluginBackend::Create(
    mHost.get(), std::move(spec), std::move(post), std::move(callbacks));
  dprint("[plugin {}] starting back end", plugin.mID);
  const auto& backend = mBackends
                          .emplace(
                            key,
                            Backend {
                              .mPluginID = plugin.mID,
                              .mHandle = std::move(handle),
                              .mSimDcsRead = plugin.mPermissions.mSimDcsRead,
                            })
                          .first->second;
  // Pages first, so `pages()` is set during `start()` and the replay.
  PushPages(plugin.mID);
  if (backend.mSimDcsRead) {
    for (auto&& event: StartupEvents(mCache)) {
      backend.mHandle->DcsEvent(std::move(event));
    }
  }
  SendPageEvent(plugin.mID, "pluginBackendStarted", nlohmann::json::object());
}

void PluginRuntime::PushPages(std::string_view pluginID) {
  const auto backend = FindRunning(pluginID);
  if (!backend) {
    return;
  }
  std::vector<uint64_t> pages;
  for (auto&& [id, page]: mPages) {
    if (page.mPluginID == pluginID) {
      pages.push_back(id);
    }
  }
  backend->mHandle->SetPages(std::move(pages));
}

void PluginRuntime::OnBackendMessage(
  uint64_t key,
  std::optional<uint64_t> browserID,
  std::string message) {
  const auto it = mBackends.find(key);
  if (it == mBackends.end()) {
    return;
  }
  const auto& pluginID = it->second.mPluginID;
  auto detail = nlohmann::json::parse(message, nullptr, false);
  if (detail.is_discarded()) {
    dprint.Warning(
      "[plugin {}] message to its pages is not valid JSON; sending it as a "
      "string",
      pluginID);
    detail = std::move(message);
  }
  if (!browserID) {
    SendPageEvent(pluginID, "pluginBackendMessage", detail);
    return;
  }
  // Only to a page of this plugin.
  if (
    const auto page = mPages.find(*browserID);
    page != mPages.end() && page->second.mPluginID == pluginID) {
    page->second.mSink.mSendEvent("pluginBackendMessage", detail);
  }
}

void PluginRuntime::StopBackend(Backend& backend, std::string reason) {
  dprint("[plugin {}] stopping back end ({})", backend.mPluginID, reason);
  backend.mStopReason = std::move(reason);
  backend.mHandle->Stop();
}

void PluginRuntime::OnBackendStopped(
  uint64_t key,
  int32_t reason,
  std::string message) {
  const auto it = mBackends.find(key);
  if (it == mBackends.end()) {
    return;
  }
  auto backend = std::move(it->second);
  mBackends.erase(it);
  if (mDisposed && mBackends.empty()) {
    mBackendsGone.SetEvent();
  }
  // Requests it never answered; a late reply is ignored.
  const auto unanswered = mPending
    | std::views::filter([key](const auto& pair) {
                            return pair.second.mBackendKey == key;
                          })
    | std::views::keys | std::ranges::to<std::vector<uint64_t>>();
  for (const auto id: unanswered) {
    Resolve(id, std::unexpected {std::string {"plugin stopped"}});
  }
  if (backend.mStopReason) {
    SendPageEvent(
      backend.mPluginID,
      "pluginBackendStopped",
      {{"reason", *backend.mStopReason}, {"message", ""}});
    dprint(
      "[plugin {}] back end stopped ({})",
      backend.mPluginID,
      *backend.mStopReason);
    // Starts a replacement that waited for this instance to stop. Never
    // loops: it starts only what the schedule still wants.
    Reschedule();
    return;
  }

  // Not requested: a fault. The worker keeps the handle until `Stop()`.
  backend.mHandle->Stop();
  if (message.empty()) {
    message = std::format(_("stop code {}"), reason);
  }
  dprint.Warning(
    "[plugin {}] back end stopped on a fault ({}): {}",
    backend.mPluginID,
    reason,
    message);
  mStoppedThisMission.insert_or_assign(backend.mPluginID, message);
  SetStatus(backend.mPluginID, {State::Stopped, message});
  SendPageEvent(
    backend.mPluginID,
    "pluginBackendStopped",
    {{"reason", "fault"}, {"message", message}});
}
#endif

}// namespace OpenKneeboard

# Phase 3b: Plugin Runtime (Mission Lifecycle, Page Bridge, DCS Data) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Run installed, approved plugin back ends while a DCS mission runs, feed them DCS data, connect them to their pages, and show their state on their tabs.

**Architecture:** The DCS hook gains fuel, route, stop and pause events. In the app, three pure units decide what to forward (`PluginDcsEvents`), when a mission runs (`PluginMission`) and which plugins should run (`PluginSchedule`). `PluginBackend` wraps one plugin's C handle with its own serial worker thread, so no `okb_plugin_*` call ever runs on the UI thread. `PluginRuntime`, owned by `KneeboardState`, glues these to app events, tabs and CEF pages. `PluginTab` and the WinUI `TabPage` show "approval needed" and "stopped" states.

**Tech Stack:** C++23 / C++/WinRT (app-common, app-winui3), the Phase 3a C API (`okb_plugin_ffi.h`, `OpenKneeboard-PluginHost.dll`), CEF process messages, Lua (DCS hook), GoogleTest.

**Spec:** `docs/superpowers/specs/2026-12-16-phase3-plugin-host-design.md` (Sections 5.3-5.8 for this phase; 5.9 samples and 5.10 contract docs are Phase 3c).

## Global Constraints

- US English in code comments, docs, UI text and commit messages. UI text goes through `_()`.
- The plugin host is x64 only: guard every use of `okb_plugin_*` with `#ifdef _WIN64`, as `PluginComponentValidate.cpp` does. The 32-bit build must still compile.
- No `okb_plugin_*` call on the UI thread (anti-goal: "Any plugin call that can block the app's UI thread"). Calls on one handle are made one at a time, from that plugin's own worker thread.
- Callbacks from the host never block and never call `okb_plugin_*`; they post to the UI thread (`okb_plugin_ffi.h` callback contract). `page_reply` and `stopped` may arrive on the thread calling `okb_plugin_stop`.
- A plugin starts with its **declared** permissions (`ToHostPermissionsJSON(plugin.mPermissions)`), and only if `IsCoveredBy(plugin.mPermissions, approval)` holds for its stored approval (`AppSettings::mPluginApprovals`).
- Lifecycle (spec 5.4): run while a DCS mission runs, if one of the plugin's tab types is a tab in the active profile; one instance per plugin; mission end = `dcs/SimulationStop`, or 30 s with no `dcs/` events while not paused, or app exit.
- Forwarded DCS events (spec 5.7): `Aircraft`, `Terrain`, `SelfData`, `Bullseye`, `Origin`, `Mission`, `MissionTime`, `SimulationStart`, `Message`, `FuelState`, `Route`. Never `InstallPath` or `SavedGamesPath`. `Mission` becomes the file name only. Plain-string payloads (`Aircraft`, `Terrain`, `Mission`) are wrapped as JSON strings.
- A plugin that stops on a fault stays stopped for the rest of that mission, until its tab is reloaded (spec 5.8).
- Plugin data directory: `%LocalAppData%\OpenKneeboard\PluginData\<IDHash>\` (spec 5.4).
- Settings JSON stays backward compatible; `v1.json` plugins and their tabs behave exactly as today.
- Stage files by explicit path. Never commit `build-tests/`, `build-tests-32/`, `build-tests-configure.log`, `.superpowers/` or `target/`.
- Commit messages end with:
  `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`
  `Claude-Session: https://claude.ai/code/session_01WuPBRCdhTyBWBwyAvzChPK`
- Gates: `cmake --build build-tests --config Debug --target OpenKneeboard-App-WinUI3 OpenKneeboard-Tests`, then `ctest --test-dir build-tests -C Debug`. Don't run them while the OpenKneeboard app is running.

## Review Focus

1. **OpenKneeboard started while already in a mission:** DCS doesn't resend `SimulationStart`, so plugins must start on the first `dcs/MissionTime` (only sent while the simulation runs). Test in Task 3.
2. **A plugin started mid-mission** (tab added, profile switched): `Route` is only sent when it changes, so the plugin must get the latest value of each forwarded event before live ones. Tests in Task 2 (cache) and Task 6 (replay order).
3. **A mission paused for more than 30 s:** plugins keep running. Test in Task 3.
4. **DCS killed or crashed:** plugins stop within about 31 s, and pages get `pluginBackendStopped` with reason `missionEnded`. Test in Task 3.
5. **A faulted plugin and tab or profile churn in the same mission:** it stays stopped, and restarts only on tab reload or the next mission. Tests in Task 4 and Task 6.

---

### Task 1: DCS hook events

**Files:**
- Modify: `src/dcs-hook/OpenKneeboardDCSExt.lua` (`sendState()` at :86, callbacks after `onSimulationStart` at :191)
- Modify: `src/app/app-common/include/OpenKneeboard/DCSEvents.hpp`

**Interfaces:**
- Produces: events `dcs/FuelState`, `dcs/Route`, `dcs/SimulationStop`, `dcs/SimulationPause`, `dcs/SimulationResume`; constants `EVT_BULLSEYE` (`"dcs/Bullseye"`, sent today but missing), `EVT_FUEL_STATE`, `EVT_ROUTE`, `EVT_SIMULATION_STOP`, `EVT_SIMULATION_PAUSE`, `EVT_SIMULATION_RESUME` in `DCSEvents.hpp`.

- [ ] **Step 1: Add the constants** to `DCSEvents.hpp` next to the existing `EVT_*` values.
- [ ] **Step 2: FuelState in `sendState()`:** if `Export.LoGetEngineInfo` exists and returns a table with `fuel_internal`, append `{"FuelState", net.lua2json({fuel_internal = e.fuel_internal, fuel_external = e.fuel_external})}`. Send nothing if the function is missing or returns nil (export restrictions).
- [ ] **Step 3: Route in `sendState()`:** if `Export.LoGetRoute` exists and returns non-nil, encode it with `net.lua2json`; append `{"Route", json}` only when it differs from `state.routeJSON`, then store it. Reset `state.routeJSON = nil` in `onMissionLoadBegin` and `onSimulationStart`, so every mission sends it once.
- [ ] **Step 4: Callbacks:** `callbacks.onSimulationStop` sends `SimulationStop` with `net.lua2json({})` and resets `state.routeJSON`. `callbacks.onSimulationPause` / `onSimulationResume` send `SimulationPause` / `SimulationResume` with `net.lua2json({})`. Register them the same way the existing callbacks are registered.
- [ ] **Step 5: Verify:** if `luac` is on PATH, run `luac -p src/dcs-hook/OpenKneeboardDCSExt.lua` (expect no output); otherwise record in the report that the Lua was review-only. Build the app (gate command); expect success.
- [ ] **Step 6: Commit** `src/dcs-hook/OpenKneeboardDCSExt.lua` and `DCSEvents.hpp`: `feat(dcs-hook): send fuel, route, stop and pause events`.

DCS behavior (fuel units, `LoGetRoute` in multiplayer, pause callbacks) can only be checked in DCS; Task 9 puts it on the manual checklist.

### Task 2: DCS event filter and cache

**Files:**
- Create: `src/app/app-common/include/OpenKneeboard/PluginDcsEvents.hpp`, `src/app/app-common/PluginDcsEvents.cpp`
- Test: `src/tests/PluginDcsEvents_test.cpp` (add to `src/tests/CMakeLists.txt`)

**Interfaces:**
- Produces:
  ```cpp
  struct PluginDcsEvent { std::string mName; std::string mPayload; auto operator<=>(const PluginDcsEvent&) const = default; };
  // apiName is the full APIEvent name ("dcs/SelfData"); nullopt if not forwarded.
  std::optional<PluginDcsEvent> ToPluginDcsEvent(std::string_view apiName, std::string_view value);
  class PluginDcsEventCache {
   public:
    void Remember(const PluginDcsEvent&);          // ignores Message
    std::vector<PluginDcsEvent> Snapshot() const;  // latest per name, in first-seen order
    void Clear();
  };
  ```

- [ ] **Step 1: Write the failing tests:**
  ```cpp
  TEST(PluginDcsEvents, ForwardsAllowListedNamesWithoutPrefix) // each of the 11 names → mName without "dcs/"
  TEST(PluginDcsEvents, DropsPathsAndUnknown) // dcs/InstallPath, dcs/SavedGamesPath, dcs/SimulationStop, dcs/SimulationPause, dcs/Foo, "MultiEvent", "SelfData" (no prefix) → nullopt
  TEST(PluginDcsEvents, WrapsPlainStrings) // Aircraft "F-16C_50" → "\"F-16C_50\"" ; Terrain "Caucasus" → "\"Caucasus\"" ; Aircraft R"(a"b\c)" → nlohmann::json::parse(payload) == R"(a"b\c)"
  TEST(PluginDcsEvents, MissionIsFileNameOnly) // R"(C:\Users\x\Saved Games\DCS\Missions\Op Red.miz)" → "\"Op Red.miz\"" ; "/a/b/c.miz" → "\"c.miz\""
  TEST(PluginDcsEvents, JsonPayloadsPassThrough) // SelfData R"({"LatLongAlt":{"Lat":1}})" → payload unchanged
  TEST(PluginDcsEventCache, KeepsLatestPerNameInFirstSeenOrder) // Remember Route r1, SelfData s1, Route r2 → Snapshot == {Route r2, SelfData s1}
  TEST(PluginDcsEventCache, IgnoresMessages) // Remember Message m → Snapshot empty
  TEST(PluginDcsEventCache, ClearEmpties)
  ```
- [ ] **Step 2: Run** `ctest --test-dir build-tests -C Debug -R PluginDcsEvent` after building `OpenKneeboard-Tests`. Expect a build failure (missing header): RED.
- [ ] **Step 3: Implement** both in `PluginDcsEvents.cpp`. Wrap strings with `nlohmann::json(std::string{...}).dump()`; take the file name after the last `\` or `/`.
- [ ] **Step 4: Run** the same command. Expect all PASS.
- [ ] **Step 5: Commit** the four files: `feat(plugins): DCS event filter and cache for plugin back ends`.

### Task 3: Mission clock

**Files:**
- Create: `src/app/app-common/include/OpenKneeboard/PluginMission.hpp`, `src/app/app-common/PluginMission.cpp`
- Test: `src/tests/PluginMission_test.cpp`

**Interfaces:**
- Produces:
  ```cpp
  class PluginMission {
   public:
    using Clock = std::chrono::steady_clock;
    static constexpr auto SilenceTimeout = std::chrono::seconds(30);
    enum class Change { None, Started, Restarted, Ended };
    Change OnAPIEvent(std::string_view apiName, Clock::time_point now);
    Change OnTick(Clock::time_point now);
    bool IsRunning() const noexcept;
  };
  ```
- Rules: any `dcs/` event refreshes "last seen"; non-`dcs/` events are ignored. `SimulationStart` starts (or `Restarted` if already running). `MissionTime` while not running starts (Review Focus 1). `SimulationStop` ends. `SimulationPause` suspends the silence rule; `SimulationResume` restores it and refreshes "last seen". `OnTick` ends a running, unpaused mission once `now - lastSeen >= SilenceTimeout`. A new mission clears the paused flag.

- [ ] **Step 1: Write the failing tests** (use `Clock::time_point{}` plus offsets, never the real clock):
  ```cpp
  TEST(PluginMission, StartStop) // Start → Started, IsRunning; Stop → Ended, !IsRunning; Stop again → None
  TEST(PluginMission, StartWhileRunningRestarts)
  TEST(PluginMission, MissionTimeStartsWhenNotRunning) // Review Focus 1; second MissionTime → None
  TEST(PluginMission, OtherDcsEventsDoNotStart) // dcs/SelfData, dcs/Aircraft while stopped → None
  TEST(PluginMission, SilenceEndsAfter30s) // start at t0; OnTick(t0+29s) None; OnTick(t0+30s) Ended
  TEST(PluginMission, EventsRefreshSilence) // SelfData at t0+20s; OnTick(t0+45s) None; OnTick(t0+50s) Ended
  TEST(PluginMission, PauseSuspendsSilence) // Pause at t0+1s; OnTick(t0+10min) None; Resume at t0+10min; OnTick(t0+10min+29s) None; +30s Ended
  TEST(PluginMission, NonDcsEventsIgnored) // "RemoteUserAction" never changes state or refreshes silence
  ```
- [ ] **Step 2: Run** `ctest ... -R PluginMission`. Expect RED.
- [ ] **Step 3: Implement** in `PluginMission.cpp`.
- [ ] **Step 4: Run** again. Expect PASS.
- [ ] **Step 5: Commit** the four files: `feat(plugins): mission clock for plugin back ends`.

### Task 4: Back-end schedule

**Files:**
- Create: `src/app/app-common/include/OpenKneeboard/PluginSchedule.hpp`, `src/app/app-common/PluginSchedule.cpp`
- Test: `src/tests/PluginSchedule_test.cpp`

**Interfaces:**
- Consumes: `Plugin` (`HasComponent()`, `mTabTypes[].mID`, `mPermissions`, `mID`), `IsCoveredBy` from `PluginApproval.hpp`.
- Produces:
  ```cpp
  struct PluginSchedule {
    std::set<std::string> mRun;             // plugin IDs to run now
    std::set<std::string> mApprovalNeeded;  // assigned to a tab but not covered by an approval
  };
  PluginSchedule SchedulePluginBackends(
    const std::vector<Plugin>& installed,
    const std::set<std::string>& activeTabTypeIDs,   // tab types of PluginTabs in the active profile
    const std::map<std::string, Plugin::Permissions>& approvals,
    bool missionRunning,
    const std::set<std::string>& stoppedThisMission);
  ```

- [ ] **Step 1: Write the failing tests:**
  ```cpp
  TEST(PluginSchedule, V1PluginNeverRuns)             // no component → in neither set
  TEST(PluginSchedule, UnassignedPluginDoesNotRun)     // component, no active tab → neither set
  TEST(PluginSchedule, ApprovedAssignedPluginRuns)     // mRun == {id}
  TEST(PluginSchedule, UnapprovedNeedsApproval)        // no approval → mApprovalNeeded == {id}, mRun empty
  TEST(PluginSchedule, NarrowerApprovalNeedsApproval)  // declared NetHttp{a,b}, approved NetHttp{a} → approval needed
  TEST(PluginSchedule, NothingRunsOutsideMission)      // missionRunning=false → mRun empty; mApprovalNeeded still reported
  TEST(PluginSchedule, StoppedPluginStaysStopped)      // Review Focus 5: id in stoppedThisMission → not in mRun
  TEST(PluginSchedule, OneEntryForManyTabs)            // two tab types of one plugin active → mRun == {id}
  ```
- [ ] **Step 2: Run** `ctest ... -R PluginSchedule`. Expect RED.
- [ ] **Step 3: Implement** in `PluginSchedule.cpp`.
- [ ] **Step 4: Run** again. Expect PASS.
- [ ] **Step 5: Commit** the four files: `feat(plugins): decide which plugin back ends run`.

### Task 5: `PluginBackend`, one plugin's handle and worker

**Files:**
- Create: `src/app/app-common/include/OpenKneeboard/PluginBackend.hpp`, `src/app/app-common/PluginBackend.cpp`
- Test: `src/tests/PluginBackend_test.cpp` (x64 only; register it in the existing `_WIN64` block of `src/tests/CMakeLists.txt` that builds `PluginHostFFI_test.cpp`, reusing `OKB_TEST_GUEST_MINIMAL`)

**Interfaces:**
- Consumes: `PluginDcsEvent` (Task 2); `okb_plugin_ffi.h` (`okb_plugin_start`, `okb_plugin_page_message`, `okb_plugin_dcs_event`, `okb_plugin_set_pages`, `okb_plugin_stop`, `OKB_PLUGIN_*` codes).
- Produces:
  ```cpp
  class PluginBackend final : public std::enable_shared_from_this<PluginBackend> {
   public:
    static constexpr int32_t StopStartFailed = -1;  // not an OKB_PLUGIN_STOP_* code
    struct Spec { std::string mID; std::filesystem::path mWasm; std::filesystem::path mDataDir; std::string mPermissionsJSON; };
    struct Callbacks {
      std::function<void(uint64_t page, std::string message)> mPostToPage;
      std::function<void(std::string message)> mPostToAllPages;
      std::function<void(uint64_t request, std::expected<std::string, std::string> reply)> mReply;
      std::function<void(int32_t reason, std::string message)> mStopped;  // exactly once
    };
    using Post = std::function<void(std::function<void()>)>;  // runs work on the owner's thread
    static std::shared_ptr<PluginBackend> Create(const okb_plugin_host*, Spec, Post, Callbacks);
    // All return at once; work runs in call order on this backend's worker thread.
    void PageMessage(uint64_t page, uint64_t request, std::string message);
    void DcsEvent(PluginDcsEvent);
    void SetPages(std::vector<uint64_t>);
    void Stop();
  };
  ```
- Behavior: `Create` queues the start. Every callback reaches its `Callbacks` member only through `Post`, never on the calling thread. A `BUSY` or `STOPPED` result from `okb_plugin_page_message` becomes `mReply(request, unexpected("busy" | "plugin stopped"))`. Calls after stop answer page messages with "plugin stopped" and drop everything else. A failed start reports `mStopped(StopStartFailed, error)`. `log` goes to `dprint` with a `[plugin <id>]` prefix. The worker thread is detached and holds a `shared_ptr` to the backend until its stop has finished, so releasing the last outside reference never blocks.

- [ ] **Step 1: Write the failing tests.** The test `Post` pushes into a mutex-guarded queue that the test drains, waiting up to 5 s:
  ```cpp
  TEST(PluginBackend, EchoReplies)            // PageMessage(1, 7, "echo:hi") → mReply(7, "hi")
  TEST(PluginBackend, PostReachesPages)       // "post:hello" → mPostToPage or mPostToAllPages with "hello" (match the guest)
  TEST(PluginBackend, RepliesInOrder)         // requests 1..20 "echo:<n>" → replies in order 1..20
  TEST(PluginBackend, PanicStopsOnce)         // "panic" → mStopped once with OKB_PLUGIN_STOP_TRAP; later PageMessage → reply error "plugin stopped"
  TEST(PluginBackend, StopReportsOnce)        // Stop(); Stop() → mStopped exactly once
  TEST(PluginBackend, StartFailureReportsStopped) // nonexistent wasm → mStopped(StopStartFailed, non-empty), no other callback
  TEST(PluginBackend, CallbacksOnlyThroughPost)   // no callback runs until the test drains the queue
  ```
- [ ] **Step 2: Run** `ctest ... -R PluginBackend`. Expect RED.
- [ ] **Step 3: Implement** in `PluginBackend.cpp` (worker: `std::mutex` + `std::condition_variable` + `std::deque<std::function<void()>>`; the C callbacks' `context` is a heap struct freed in `stopped`, or by the start-failure path).
- [ ] **Step 4: Run** again. Expect PASS. Then the full gates.
- [ ] **Step 5: Commit** the four files: `feat(plugins): per-plugin back-end wrapper with its own worker`.

### Task 6: `PluginRuntime`, lifecycle and tab states

**Files:**
- Create: `src/app/app-common/include/OpenKneeboard/PluginRuntime.hpp`, `src/app/app-common/PluginRuntime.cpp`
- Modify: `src/app/app-common/include/OpenKneeboard/KneeboardState.hpp`, `src/app/app-common/KneeboardState.cpp` (own it; dispose it first in `DisposeAsync`)
- Modify: `src/lib/include/OpenKneeboard/Filesystem.hpp`, `src/lib/Filesystem.cpp` (`GetPluginDataDirectory()` = `GetLocalAppDataDirectory() / "PluginData"`, created lazily like `GetInstalledPluginsDirectory`)
- Modify: `src/app/app-common/Tab/include/OpenKneeboard/PluginTab.hpp`, `src/app/app-common/Tab/PluginTab.cpp`
- Test: `src/tests/PluginRuntime_test.cpp` (the pure helper below)

**Interfaces:**
- Consumes: Tasks 2-5; `KneeboardState::evAPIEvent`, `evCurrentProfileChangedEvent`, `GetTabsList()->evTabsChangedEvent`, `GetPluginStore()` and its `evTabTypesChanged` (fires on install or uninstall), `GetAppSettings().mPluginApprovals`.
- Produces:
  ```cpp
  class PluginRuntime final : private EventReceiver {
   public:
    enum class State { None, NotRunning, ApprovalNeeded, Running, Stopped };
    struct Status { State mState {State::None}; std::string mStoppedReason; };
    static std::shared_ptr<PluginRuntime> Create(KneeboardState*);
    task<void> DisposeAsync();                 // stops every back end (reason appExit)
    Status GetStatus(std::string_view pluginID) const;
    void Reschedule();                         // after approvals, plugins or tabs change
    void OnTabReloaded(std::string_view pluginID); // clears a fault stop, then Reschedule()
    Event<std::string> evStatusChanged;         // plugin ID
  };
  std::shared_ptr<PluginRuntime> KneeboardState::GetPluginRuntime() const;
  // Pure helper, tested: events a newly started back end receives first.
  std::vector<PluginDcsEvent> StartupEvents(const PluginDcsEventCache&);
  ```
- Behavior:
  - Everything except `PluginBackend` work runs on the UI thread.
  - On each `evAPIEvent`: feed `PluginMission`. If the event is forwardable, `Remember` it, then send it to running back ends whose plugin has `SimDcsRead` (the host also drops it otherwise).
  - `Started` / `Ended` / `Restarted` → `Reschedule()`; so do `evTabsChangedEvent`, `evCurrentProfileChangedEvent` and `evTabTypesChanged`. `Restarted` first stops every running back end (reason `missionEnded`), then reschedules. `Ended` also clears the cache and the stopped-this-mission set.
  - A 1 s tick: a `winrt::resume_after` loop that returns to the UI thread, stopped by `DisposeAsync`, as `SteamVRKneeboard.cpp` loops. It calls `PluginMission::OnTick`.
  - `Reschedule()` computes `SchedulePluginBackends` and stops back ends no longer wanted (reason `missionEnded` if the mission ended, else `removed`). It starts the new ones with `Spec{id, installDir / component path, GetPluginDataDirectory() / IDHash, ToHostPermissionsJSON(mPermissions).dump()}`, then sends each `StartupEvents` entry and the current page list. The component path is `plugin.mJSONPath.parent_path() / plugin.mComponent->mPath`. The runtime records why it asked a back end to stop (`missionEnded`, `removed`, `appExit`) before calling `Stop()`; that reason is what pages see.
  - An `mStopped` that the runtime didn't request is a fault: add the plugin to stopped-this-mission, set the status to `Stopped` with the message, and log it.
  - Every status change emits `evStatusChanged`.
- `PluginTab`:
  - New states `ApprovalNeeded` and `BackendStopped`, derived from `GetStatus` on `evStatusChanged`, with a repaint.
  - They render with the existing error renderer: `_("Plugin needs approval: open OpenKneeboard to approve it")` and `std::format(_("Plugin stopped: {}"), reason)`.
  - `Reload()` calls `OnTabReloaded(plugin.mID)`.
  - `v1.json` plugin tabs never change state.

- [ ] **Step 1: Write the failing test:**
  ```cpp
  TEST(PluginRuntime, StartupEventsReplayLatest) // Review Focus 2: cache with Route r1, Aircraft a, Route r2 → StartupEvents == {Route r2, Aircraft a}
  ```
- [ ] **Step 2: Run** `ctest ... -R PluginRuntime`. Expect RED.
- [ ] **Step 3: Implement** `PluginRuntime`, the `KneeboardState` ownership, `GetPluginDataDirectory()` and the `PluginTab` states. Guard back-end creation with `#ifdef _WIN64`; on 32-bit builds `Reschedule()` only reports approval states.
- [ ] **Step 4: Run** the full gates. Expect all tests PASS and the app to build.
- [ ] **Step 5: Commit** the listed files: `feat(plugins): run plugin back ends for the mission and show their state`.

### Task 7: Page bridge

**Files:**
- Modify: `src/app/app-common/include/OpenKneeboard/WebPageSourceSettings.hpp` (internal, not saved: `std::string mPluginID;`)
- Modify: `src/app/app-common/Tab/PluginTab.cpp` (set `mPluginID` for a plugin with a component)
- Modify: `src/app/app-common/PageSource/ChromiumPageSource_Client.hpp/.cpp`
- Modify: `src/app/app-common/PluginRuntime.hpp/.cpp` (page registry and requests)
- Modify: `data/OpenKneeboardAPI.js`, `data/OpenKneeboard-Experimental-Plugins.d.ts`
- Test: `src/tests/PluginRuntime_test.cpp`

**Interfaces:**
- Produces on `PluginRuntime`:
  ```cpp
  struct PageSink { std::function<void(std::string_view name, const nlohmann::json& detail)> mSendEvent; };
  void RegisterPage(std::string_view pluginID, uint64_t browserID, PageSink);
  void UnregisterPage(uint64_t browserID);
  task<std::expected<nlohmann::json, std::string>> SendToBackend(std::string_view pluginID, uint64_t browserID, nlohmann::json message);
  // Pure helper, tested:
  std::expected<nlohmann::json, std::string> ParseBackendReply(std::expected<std::string, std::string>);
  ```
- JS API (spec 5.6), enabled with `EnableJSAPI("PluginBackend")` only for a page whose plugin has a component and `UITab`:
  - `OpenKneeboard.SendToPluginBackend(message: any): Promise<any>` (`okbjs/SendToPluginBackend`, one JSON argument; the message is sent as `message.dump()`).
  - Events on the `OpenKneeboard` object via `okbEvent/apiEvent`:
    - `pluginBackendMessage` (detail: the message parsed as JSON; if it isn't valid JSON, the raw string, with a `dprint` warning);
    - `pluginBackendStarted` (detail `{}`);
    - `pluginBackendStopped` (detail `{"reason": "missionEnded" | "removed" | "appExit" | "fault", "message": string}`).
- Behavior:
  - A `Client` registers its browser ID in `OnAfterCreated` and unregisters in `OnBeforeClose`.
  - The runtime pushes the page list (`SetPages`) on every change.
  - A page that registers while its back end runs gets `pluginBackendStarted` at once.
  - `SendToBackend` errors: `"not running"` when no back end runs; otherwise `"busy"`, `"plugin stopped"` or the plugin's own error text.
  - A reply that isn't valid JSON → `"plugin returned invalid JSON"`.
  - Request IDs come from one runtime-wide counter, never reused.
  - Every pending request is answered: replies, `mStopped`, and `DisposeAsync` all resolve it.
  - Enable the API by the mechanism existing always-on page APIs use. If there is none, send `okbEvent/enableAPI` from `OnLoadStart` of the main frame, so every new JS context gets it.

- [ ] **Step 1: Write the failing tests:**
  ```cpp
  TEST(PluginRuntime, ParseBackendReplyJson)     // ok R"({"a":1})" → json{{"a",1}}
  TEST(PluginRuntime, ParseBackendReplyInvalid)  // ok "not json" → unexpected("plugin returned invalid JSON")
  TEST(PluginRuntime, ParseBackendReplyError)    // unexpected("busy") → unexpected("busy")
  ```
- [ ] **Step 2: Run** `ctest ... -R PluginRuntime`. Expect RED.
- [ ] **Step 3: Implement** the registry, `SendToBackend`, the `Client` hooks, `okbjs/SendToPluginBackend` in the `IMPLEMENT_JS_API` list, the JS shim (`#ActivateAPI` case `"PluginBackend"`) and the typings.
- [ ] **Step 4: Run** the full gates. Expect PASS and a successful build.
- [ ] **Step 5: Commit** the listed files: `feat(plugins): page bridge between plugin tabs and back ends`.

### Task 8: Approve from the app

**Files:**
- Modify: `src/app/app-winui3/InstallPlugin.cpp` (extract the permission dialog), plus a declaration in the header that already declares `InstallPlugin` (find it with `git grep -n "task<void> InstallPlugin("`)
- Modify: `src/app/app-winui3/TabPage.xaml`, `TabPage.xaml.h`, `TabPage.xaml.cpp`

**Interfaces:**
- Produces:
  ```cpp
  // Shows the same permission text as install; on confirm stores the approval
  // (mPluginApprovals[plugin.mID] = plugin.mPermissions), saves settings and
  // calls GetPluginRuntime()->Reschedule(). Returns whether the user approved.
  task<bool> ApprovePluginPermissions(winrt::Microsoft::UI::Xaml::XamlRoot, KneeboardState*, const Plugin&);
  ```
- Behavior:
  - The install and update flows keep their current text and buttons and call the shared helper for the permission part.
  - `TabPage` shows an `InfoBar` (`_("This plugin needs your approval before it can run.")`) with an `_("Approve…")` button. It appears while the shown tab is a `PluginTab` whose plugin status is `ApprovalNeeded`, and updates on `evStatusChanged`.
  - The button calls `ApprovePluginPermissions`.

- [ ] **Step 1: Extract** the helper and switch the install and update paths to it (no behavior change).
- [ ] **Step 2: Add** the `InfoBar` and its wiring.
- [ ] **Step 3: Run** the full gates. Expect PASS and a successful build. The dialog and banner are checked by hand (Task 9 checklist).
- [ ] **Step 4: Commit** the listed files: `feat(plugins): approve a plugin from its tab`.

### Task 9: Internal docs and manual checklist

**Files:**
- Modify: `docs/internals/plugin-host.md`

- [ ] **Step 1: Add a "Phase 3b" section:**
  - Lifecycle rules (Global Constraints).
  - Which thread calls what: UI thread vs. the `PluginBackend` worker.
  - The forwarded event list, with the new payloads: `FuelState` `{fuel_internal, fuel_external}`; `Route` as `LoGetRoute()` returns it; `SimulationStop`, `SimulationPause` and `SimulationResume`, which are app-only.
  - The JS bridge names.
  - The replay of latest events to late starters.
- [ ] **Step 2: Add the manual checklist:**
  - Start and end a single-player mission: plugin runs, then stops.
  - Pause for more than 60 s: plugin keeps running.
  - Kill DCS: plugin stops within about 31 s.
  - Start OpenKneeboard mid-mission: plugin starts.
  - Add, then remove, the plugin's tab mid-mission.
  - Switch profiles mid-mission.
  - Approval-needed banner and Approve flow.
  - A faulting test plugin shows "Plugin stopped", stays stopped through a profile switch, and restarts on tab reload.
  - Bridge round trip.
  - `FuelState` units recorded for two modules.
  - `Route` present in single player and on a multiplayer server.
  - `v1.json` plugin unchanged.
- [ ] **Step 3: Commit** `docs/internals/plugin-host.md`: `docs(plugins): Phase 3b runtime notes and manual checklist`.

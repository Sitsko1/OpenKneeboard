# Plugin host

Version 2 plugins ship a WebAssembly component (`v2.json` with a `Component`
path and a `Permissions` block). The app validates the component against the
declared permissions with the plugin host (`OpenKneeboard-PluginHost.dll`,
x64 only) before installing, and records the approved permissions in the app
settings (`PluginApprovals`).

## Plugin zip file names

The names inside a plugin zip (`.OpenKneeboardPlugin`) are checked before
anything is installed; the whole zip is refused if any name breaks the rules.
`\` is treated as `/`; a trailing `/` marks a directory. Which rules apply
depends on the plugin:

* Plugins without a component (`v1.json`, or `v2.json` with no `Component`)
  keep their existing freedom with names. Only these are refused: empty names,
  NUL, a `:` anywhere, absolute paths, drive letters, and `..` segments.
  `__MACOSX/` and `.DS_Store` entries install as before.
* Plugins with a component (they run code) must use strict names:
  * Each path segment starts with a letter, digit, `_` or `-`, and then
    contains only letters, digits, `_`, `-`, `.` and spaces (ASCII only: no `~`,
    `:`, `$`, or non-ASCII characters; no leading dots).
  * A segment does not end in a dot or space, and its name before the first `.`
    is not a Windows device name (`CON`, `PRN`, `AUX`, `NUL`, `COM0`-`COM9`,
    `LPT0`-`LPT9`).
  * No empty, `.` or `..` segments.
  * No two entries may differ only by case, and no name may be both a file and
    a directory.

Which kind of plugin a zip is comes from the manifest: an entry that Windows
would resolve to `v2.json` (ignoring case, `.` segments, and trailing dots and
spaces) is the manifest, and two such entries are refused. All files are
extracted create-new only into a fresh directory, and a zip whose extraction
leaves a `v2.json` that was not the chosen manifest is refused.

## Phase 3a manual checks

The install and update dialogs have no automated UI test; check them by hand.

### Building a test plugin by hand

1. Build the `full` guest, using the same command as
   `rust/crates/okb-plugin-host/tests/common/mod.rs`:

   ```
   cargo build --release --target wasm32-wasip2 --manifest-path rust/test-guests/Cargo.toml --target-dir <some dir>
   ```

   (`rustup target add wasm32-wasip2` first if needed.) The component is
   `<some dir>/wasm32-wasip2/release/full.wasm`.
2. Write `v2.json`. The install code still requires a non-empty `Metadata`
   (name, readable version, semantic version, minimum version) and at least one
   tab type whose ID starts with `<ID>;`:

   ```json
   {
     "ID": "full.manual-check.invalid",
     "Metadata": {
       "PluginName": "Full Test Plugin",
       "PluginReadableVersion": "1",
       "PluginSemanticVersion": "1.0.0",
       "OKBMinimumVersion": "1.10",
       "Author": "Manual check"
     },
     "Component": { "Path": "plugin.wasm" },
     "Permissions": {
       "UITab": true,
       "StoragePluginDir": true,
       "NetHttp": { "Hosts": ["api.example.invalid", "localhost"] },
       "SimDcsRead": true
     },
     "TabTypes": [
       {
         "ID": "full.manual-check.invalid;tab",
         "Name": "Full Test Tab",
         "Glyph": "\uE80F",
         "Implementation": "WebBrowser",
         "ImplementationArgs": {
           "URI": "plugin://index.html",
           "InitialSize": { "Width": 800, "Height": 1200 }
         }
       }
     ]
   }
   ```

   Add an `index.html` too if you want the tab to show something.
3. Zip `v2.json`, `plugin.wasm` (the copied `full.wasm`) and `index.html`, with
   the files at the root of the zip, and give the zip the extension
   `.OpenKneeboardPlugin`. Open it with OpenKneeboard.

### Checks

* Installing the zip above shows "Install Plugin?" with the plugin name and
  author, "This plugin will be able to:", and all four lines: "Exchange
  messages with its own kneeboard pages", "Store its own files on this
  computer", "Connect to: api.example.invalid, localhost", "Read your aircraft,
  position, fuel, route and messages from DCS".
* Cancel: nothing is installed (no folder in the plugins directory) and
  `PluginApprovals` in the settings has no entry for the plugin.
* Install: the plugin installs and `PluginApprovals` has an entry with exactly
  the declared permissions.
* Update: raise `PluginSemanticVersion` and remove `SimDcsRead` from the
  permissions; the update dialog shows the old text with no extra section, and
  after updating, the approval no longer has `SimDcsRead` (updates narrow the
  approval). Raise the version again and add `SimDcsRead` back: the dialog adds
  "This update also asks to:" with only the DCS line.
* A component plugin that declares no permissions shows "This plugin doesn't ask
  for any permissions." and still stores an approval with everything off.
* A zip whose component imports something it did not declare (for example,
  build the `full` guest but remove `NetHttp` from `Permissions`) shows the
  install error with the host's message and installs nothing.
* A `NetHttp` host that is not a plain host name (`https://x.com`, `x.com:443`,
  `*.x.com`, `""`), a duplicate host, or more than 32 hosts is refused with
  the host's message and installs nothing.
* A plugin name or author with a newline or bidi control (U+202E) shows
  U+FFFD in its place; a name over 100 characters is cut with an ellipsis.
* A `Component` path of `../x.wasm`, `/x.wasm`, `C:/x.wasm` or an empty path is
  refused with an error.
* A zip with entry names that collide on Windows (for example `plugin.wasm` and
  `Plugin.wasm`, or two `v2.json` entries), or with a `..` or absolute entry
  name, is refused with an error and installs nothing.
* A zip for a plugin with a component containing a file whose name has a
  `~`, a non-ASCII character, a leading dot, or a `:` (for example
  `PLUGIN~1.WAS`, `é.wasm`, `a:b`) is refused with an error and installs
  nothing.
* A `v1.json` zip made on a Mac (with `__MACOSX/` and `.DS_Store` entries)
  installs.
* A `v1.json` zip that also contains `v2.json::$DATA` (or any other alias that
  makes a `v2.json`) is refused and installs nothing.
* A `v1.json`-only plugin (and a `v2.json` without a `Component`) installs with
  the old dialog ("Do you want to install the plugin '...'?") and stores no
  approval.
* A v2 plugin that is already in the plugins folder loads at startup (this
  covers `PluginStore` preferring `v2.json` over `v1.json`, which has no
  automated test): restart OpenKneeboard after installing, and check the
  plugin is still listed and its tab opens. A folder holding both files uses
  `v2.json`.

## Phase 3b: the plugin runtime

`PluginRuntime` (app-common, UI-thread only) decides which plugin back ends run
and owns them. x64 only: every use of `okb_plugin_*` is under `#ifdef _WIN64`,
and on 32-bit builds nothing ever runs (the status stays "not running" and the
approval banner never appears).

### Lifecycle

* A plugin with a component runs while a DCS mission runs, if at least one of
  its tab types is a tab in the active profile. One instance per plugin: a
  replacement waits until the old instance has stopped (it holds the data
  directory), and its `stopped` callback reschedules.
* It starts with its declared permissions, and only if they are covered by its
  stored approval (`PluginApprovals`). Otherwise its status is "approval needed"
  and it does not run.
* A mission starts on `dcs/SimulationStart`, or on a `dcs/MissionTime` with
  `secondsSinceStart` above 0 (DCS doesn't resend `SimulationStart` when
  OpenKneeboard starts mid-mission; the hook sends `MissionTime` about every
  0.5 s while the simulation runs, so that start comes within about 0.5 s). The
  hook also sends `MissionTime` from the load screen and just before
  `SimulationStart`, with model time 0: those never start a mission. After
  `SimulationStop`, a `MissionTime` (a trailing frame) starts nothing until the
  next `SimulationStart`, or until 30 s have passed with no `dcs/` event.
  A mission ends on `dcs/SimulationStop`, or after 30 s with no `dcs/` event
  while not paused (killing DCS stops the plugin in about 31 s: the 30 s
  timeout plus the 1 s tick), or at app exit. At app exit the runtime stops
  every back end and waits up to 3 s, without blocking the UI thread, for them
  to stop (so `stop()` can flush storage), then logs any still stopping and
  carries on. `SimulationPause` and `SimulationResume` toggle the
  paused state; a pause never times out.
* Another `SimulationStart` while a mission is running is a restart (`Restarted`):
  running back ends stop with reason `missionEnded`, the stopped-this-mission set
  is cleared, and the latest-event cache is kept. The hook sends
  Mission/Terrain/Aircraft/Bullseye before `SimulationStart`, so the cache
  already holds the new mission's values. A real end clears both the cache and
  the set.
* A fault (the plugin stops without being asked) keeps that plugin stopped for
  the rest of the mission, through profile switches and tab changes. Its tab shows
  "Plugin stopped" with the fault text. It runs again after an explicit reload of
  its tab (`OnTabReloaded`), or at the next mission.
* Reasons for `pluginBackendStopped`: `missionEnded` (mission end or restart),
  `removed` (no longer scheduled, or restarted for a reload), `appExit`,
  `fault`.

### Threads

* UI thread: `PluginRuntime`, `PluginMission`, `PluginSchedule`, the event
  cache, page registration, and every host callback (`page_post`, `page_reply`,
  `stopped`). Callbacks never block and never call `okb_plugin_*`; they go
  through the `PluginBackend` `post` function, which enqueues on the UI
  dispatcher. `page_reply` and `stopped` may arrive on the thread that calls
  `okb_plugin_stop`.
* One worker thread per `PluginBackend`: the only thread that calls `okb_plugin_*`
  on that handle, one call at a time. The UI thread only queues work (`DcsEvent`,
  `PageMessage`, `SetPages`, `Stop`); the worker runs what was queued before
  `Stop()`, in order, then calls `okb_plugin_stop`. A queued page request may
  instead be answered "busy" (the host's queue is full) or "plugin stopped"
  (refused once `Stop()` was called, or the plugin stopped first).
* Requests accepted by the host are answered by `page_reply`, or failed with
  "plugin stopped" by `stopped`. A late reply after that is ignored.

### Forwarded DCS events

The hook sends events at most every 0.5 s (`onSimulationFrame`), plus on state
changes. The app forwards only these `dcs/` events, and only to a plugin with
`SimDcsRead`: `Aircraft`, `Terrain`, `SelfData`, `Bullseye`, `Origin`, `Mission`,
`MissionTime`, `SimulationStart`, `Message`, `FuelState`, `Route`. Never
`InstallPath` or `SavedGamesPath`.

* `Aircraft`, `Terrain`, `Mission` are wrapped as JSON strings (invalid UTF-8 is
  replaced, not an error). `Mission` is the file name only, not the full path.
* `FuelState`: `{"fuel_internal": ..., "fuel_external": ...}`, as
  `LoGetEngineInfo()` returns them (units depend on the module). Omitted when the
  engine info is unavailable.
* `Route`: as `LoGetRoute()` returns it, sent only when it changes (absent
  when export restrictions make `LoGetRoute` return nothing).
* `SimulationStop`, `SimulationPause` and `SimulationResume` are sent by the
  hook but are app-only: the runtime uses them for the mission clock, and plugins
  never see them.

Replay: the runtime keeps the latest payload of each forwarded event except
`Message`. A plugin that starts mid-mission is sent that snapshot, in
first-seen order, before it gets live events. Mission changes are processed
first, so a plugin started by an event gets it once, not twice.

### Page bridge

For a plugin with a component and the `UITab` permission, its tab pages get:

* `OpenKneeboard.SendToPluginBackend(message)` (native request
  `okbjs/SendToPluginBackend`). Enabled by `"PluginBackend": true` in the
  browser's initialization data, which the `OpenKneeboardAPI` constructor reads
  synchronously, so it exists from the first script of every document.
  Resolves with the plugin's reply. The native side wraps the reply
  as `{"reply": value}` so falsy replies (`0`, `false`, `null`) survive; the JS
  shim unwraps it. Rejects with "not running", "busy", "plugin stopped",
  "plugin returned invalid JSON", or the plugin's own error text.
* Events `pluginBackendMessage` (detail: the message as JSON, or a string if it
  isn't valid JSON), `pluginBackendStarted`, and `pluginBackendStopped` (detail
  `{reason, message}`). Messages go only to pages of the same plugin; a message
  addressed to one page is dropped if that page isn't the plugin's.
* `pluginBackendStarted` is sent when the start is queued, not once it has
  succeeded: a plugin that fails to start sends `pluginBackendStarted`, then
  `pluginBackendStopped` with reason `fault`.
* Once a main-frame document's API exists, the renderer sends
  `okb/onContextCreated`; the browser side then sends `pluginBackendStarted` if
  the back end is already running, so a new or reloaded page doesn't miss it.
  A page can get it twice if the back end starts at the same moment.

A plugin without `UITab`, or without a component, has no `SendToPluginBackend`.
Types are in `data/OpenKneeboard-Experimental-Plugins.d.ts`.

### Approval

If a plugin's tab type is in use and its approval is missing or doesn't cover
the declared permissions, the tab shows an InfoBar: "This plugin needs your
approval before it can run." with "Approve…". The dialog stores the declared
permissions as the approval, saves the settings, and calls `Reschedule()`.

### Phase 3b manual checklist

Use the `full` test plugin from the Phase 3a section (with a tab) unless
noted. Watch the log for `[plugin ...]` lines.

* Start and end a single-player mission: the plugin starts, then stops
  (`missionEnded`).
* Pause for more than 60 s: the plugin keeps running.
* Kill DCS: the plugin stops within about 31 s.
* Kill DCS while the mission is paused: the plugin keeps running until app exit
  or the next mission (a pause never times out). This is the current, known
  behavior.
* Start and end a mission with a long load (30 s or more): the plugin starts
  once, at `SimulationStart`, and stops once (no `Restarted`, no second start
  from a trailing `MissionTime`).
* Start OpenKneeboard mid-mission: the plugin starts (on the first
  `MissionTime` with model time above 0, within about 0.5 s), and gets the
  cached events.
* Exit OpenKneeboard with a plugin running: the log shows it stopped
  (`appExit`) before exit, and its storage is flushed.
* Add the plugin's tab mid-mission: it starts. Remove the tab: it stops.
* Switch profiles mid-mission, with and without the plugin's tab in the new
  profile: it stops or keeps running to match.
* Approval: with no stored approval, the tab shows the banner; "Approve…" shows
  the permissions, Approve starts the plugin (if a mission is running) and the
  banner goes away. Cancel changes nothing. On a 32-bit build the banner never
  appears.
* A test plugin that faults shows "Plugin stopped" with its message, stays
  stopped through a profile switch, and restarts when its tab is reloaded.
* Reload a plugin tab with F5 mid-mission: `pluginBackendStarted` arrives again.
* Bridge round trip: `await OpenKneeboard.SendToPluginBackend(...)` returns the
  plugin's reply; `pluginBackendMessage` events arrive; calling it with no
  back end running rejects with "not running".
* Falsy replies (`0`, `false`, `null`) round-trip as themselves.
* A plugin without `UITab`, or without a component, has no
  `SendToPluginBackend` on its pages.
* `FuelState`: record the units for two modules (for example one aircraft with
  kg and one with lb) and note them in the plugin author docs.
* `Route` is present in single player and on a multiplayer server.
* A `v1.json` plugin and its tabs behave exactly as before.

## Phase 3c manual checklist

Use the three sample plugins (CI artifact `sample-plugins`, or `plugins/package.ps1`). Author docs: `docs/api/web-dashboards/plugins-v2.md`.

* Install each sample: the dialog lists exactly three permissions (UI messages, own files, DCS data).
* Run a single-player mission with all three tabs open:
  * The map follows your own ship and shows the route.
  * The ladder shows its status, and keeps its plan through a tab switch.
  * The log lists the sortie after the mission ends, and after an app exit mid-mission.
* Change units in the settings mid-mission: all three pages update with no reload.
* On a multiplayer server with export restrictions, the pages show their "waiting" states.
* Record `FuelState` raw values against the cockpit gauge for at least two modules, and note the aircraft name (exactly as `Aircraft` reports it) and the units. Put the results in `FUEL_UNITS` in `plugins/common/src/fuel.rs`, with one test per entry in `to_kg`. Until then the table is empty and the fuel ladder shows "units unknown".

# Phase 3: WebAssembly plugin host

Parent spec: `docs/superpowers/specs/2026-11-22-rust-port-plugins-passthrough-design.md`
(Sections 4.3 and 5, Phase 3). This document refines that phase; where they differ,
this document wins and says so.

## 1. Intent

Open OpenKneeboard to outside developers who build in-flight tools for DCS: a moving
map, radio panels, fuel or landing calculators, mission planning, ATC helpers. Today's
`v1.json` web-tab plugins can show a page, but they get no sim data and run no code of
their own outside CEF, so none of these can be built well inside OpenKneeboard.

Why (owner): a plugin system open to outside developers, with a versioned contract and
enforced safeguards (parent G3); the passthrough module (Phase 4) ships later as a plugin
on this contract.

## 2. Goals, non-goals, anti-goals

**Goals**
- A plugin is an HTML page in a CEF tab (front end, as today) plus an optional
  WebAssembly component (back end) that holds logic and state and is the only part that
  uses permissioned capabilities. The page and back end talk over a message bridge.
- A semver-versioned WIT contract, `openkneeboard:plugin@1.0.0`.
- `plugin@1.0` capabilities: `ui.tab`, `storage.plugin-dir`, `net.http` (allow-listed
  hosts), `sim.dcs.read` (read-only DCS data).
- Safeguards: per-plugin memory cap and CPU budget; a hung, crashing or over-budget
  plugin is stopped, contained to itself, and the user is told.
- Permissions declared in the manifest, approved by the user at install; undeclared
  capabilities are not linked into the sandbox.
- Three sample plugins: moving map, fuel ladder, flight log.
- Contract documentation for outside developers.

**Non-goals (this phase)**
- Sending commands to the sim (two-way communication). Planned as a later minor version
  (`sim.dcs.command`); the contract is shaped so it can be added without breaking 1.0.
- Sims other than DCS (MSFS, etc.).
- `vr.passthrough-mask.publish`. **Differs from the parent spec**, which listed it as an
  initial capability: its consumer (the mask SHM section) is Phase 4b, and defining the
  interface now would freeze a guess. It is added as `plugin@1.1` in Phase 4.
- Plugin signing, a catalog or store, native plugins (parent Section 7).
- Rewriting the WinUI settings UI or CEF tabs in Rust.

**Anti-goals**
- Any plugin code, or the WebAssembly engine itself, loaded into the game process.
- Any plugin call that can block the app's UI thread.
- Breaking existing `v1.json` plugins, settings or profiles.

## 3. Constraints

- Parent constraints apply: Windows only, MSVC + CMake + vcpkg, stable Rust pinned in
  `rust/rust-toolchain.toml` (1.99.1), `unsafe` only at FFI boundaries with
  `// SAFETY:` comments, US English.
- `okb-ffi` is linked into `OpenKneeboard-SHM` (`src/lib/CMakeLists.txt:271`), which
  in-game DLLs use. **wasmtime must not be added to `okb-ffi`** or any crate the
  injectables link.
- Corrosion v0.6.1 imports crates from `rust/Cargo.toml`
  (`third-party/corrosion.cmake:31-33`); new crates are added there.
- Settings JSON stays backward compatible (new fields optional).

## 4. Approaches considered

**Where the host runs (owner chose 1).**
1. In the app process: a Rust crate runs wasmtime, reached from C++ through a C ABI.
   wasmtime's sandbox is the isolation boundary; a plugin fault traps only its own
   instance. Risk: a bug in wasmtime or our host code can crash the app; the game is
   still protected by the Phase 2 watchdog.
2. One separate host process with IPC: survives host crashes, OS-level memory cap, but
   adds an IPC protocol, lifecycle management and a two-hop page bridge.
3. One process per plugin: strongest isolation, highest overhead.
If app crashes are ever traced to the host, moving to option 2 changes only the code
behind the C ABI; the plugin contract is unaffected.

**What `ui.tab` means (my call, agreed in conversation).** WebAssembly cannot draw WinUI,
and CEF stays. Alternatives rejected: the component renders pixels (needs a drawing API,
hard to author a map or form) or a declarative form schema (too limited for a map).

**When a back end runs (owner decided).** Considered: every installed plugin while the
app runs, with a new plugins settings page; only while a tab of it is in the active
profile; while any profile has a tab of it. The owner chose: while a DCS mission runs,
for plugins assigned to a kneeboard (5.4).

**Where sim data comes from (owner chose 1).**
1. OpenKneeboard provides read-only DCS data from its existing hook, behind a permission.
2. The plugin brings its own sim connection through a new local-network capability.
3. Both.

## 5. Design

### 5.1 Crates and linking

- `rust/crates/okb-plugin-host` (new, rlib): wasmtime engine, plugin instances,
  capability implementations, limits, event queues. No C ABI.
- `rust/crates/okb-plugin-ffi` (new, **cdylib**): the C ABI over `okb-plugin-host`, with a
  cbindgen header like `okb-ffi`, shipped as its own DLL next to the app and linked
  through its import library. **Only the app loads it**, x64 only. It is a DLL, not a
  staticlib (my call, from the builder check): `app-common` already links the `okb_ffi`
  staticlib through `OpenKneeboard-SHM`, and two Rust staticlibs in one MSVC link
  duplicate the Rust std symbols. Packaging follows the Rust layer DLL from Phase 1.
  The `unsafe_code = "deny"` workspace lint is relaxed only in this crate's FFI module,
  as `okb-ffi` does.
- wasmtime, `wasmtime-wasi` and `wasmtime-wasi-http` are pinned to one version in the
  workspace. The builder picks the current release and records it.

### 5.2 Manifest: `v2.json`

`v2.json` is a superset of `v1.json` (same `ID`, `Metadata`, `TabTypes`, `CustomActions`
rules, same `.OpenKneeboardPlugin` zip, same install directory under
`Filesystem::GetInstalledPluginsDirectory()`). New optional fields:

```ts
{
  ...v1 fields,
  "Component" ?: { "Path": string },        // relative path to the .wasm in the zip
  "Permissions" ?: {
    "UITab" ?: true,                         // ui.tab
    "StoragePluginDir" ?: true,              // storage.plugin-dir
    "NetHttp" ?: { "Hosts": [string] },      // net.http, exact host names
    "SimDcsRead" ?: true                     // sim.dcs.read
  }
}
```

- One component per plugin in 1.0 (my call; `Component` is an object so a later version
  can add fields).
- Loading: a plugin directory with `v2.json` uses it; otherwise `v1.json` as today. A
  `v2.json` without `Component` behaves exactly like v1.
- Registry plugins (`Plugins\v1` values) may point at a `v2.json`; the same approval rule
  applies (5.5).
- `OKBMinimumVersion` for a plugin with a component must be at least the first release
  with this host; older OpenKneeboard reads only `v1.json` and ignores `v2.json`, so a
  plugin that wants to support both ships both files.

### 5.3 The WIT contract `openkneeboard:plugin@1.0.0`

Shape (the builder owns exact names and the `.wit` file; these semantics are binding):

- **Exports (plugin implements):**
  - `start()`: called once after instantiation, at mission start (5.4).
  - `stop()`: called at mission end before the instance is dropped, with the normal
    CPU budget, so the plugin can flush its storage.
  - `on-page-message(page: page-id, message: string) -> result<string, string>`: a
    request from one of the plugin's pages; the result resolves the page's promise.
  - `on-dcs-event(name: string, payload: string)`: only called if `sim.dcs.read` is
    granted.
  - `on-timer()`: called at a fixed interval the plugin requests.
- **Imports (host provides), each linked only if its permission is granted:**
  - `ui`: `post-to-page(page: page-id, message: string)`,
    `post-to-all-pages(message: string)`, `pages() -> list<page-id>`. (`ui.tab`)
  - `wasi:filesystem` with one preopened directory `/data`. (`storage.plugin-dir`)
  - `wasi:http/outgoing-handler` with the host allow-list. (`net.http`)
  - Always linked: `host`: `log(level, message)`, `set-timer-interval(ms: u32)`,
    `now-ms() -> u64`; `wasi:clocks`, `wasi:random`. No `wasi:sockets`, no env vars,
    no args, no stdin.
- Messages and DCS payloads are JSON text (my call: pages are JavaScript). DCS events
  that the hook sends as plain strings (`Aircraft`, `Terrain`, `Mission`) are wrapped
  as JSON strings, so every payload parses as JSON.
- `page-id` is the CEF browser identifier (`ChromiumPageSource::Client::mBrowserId`),
  valid while that page is open.
- Later minor versions only add interfaces and functions (for example `sim.dcs.command`,
  `vr.passthrough-mask.publish`). A 1.0 plugin keeps working on a 1.x host.

**Install-time validation:** the host loads the component and compares its imports with
the declared permissions. A component that imports an interface its manifest does not
declare, or any interface outside the contract, is refused at install with a clear
error. This is how "undeclared capabilities are not linked" is enforced: a component can
never be instantiated against an interface the user did not approve.

### 5.4 Execution model and limits

- One worker thread per running plugin (my call), with a bounded event queue. All calls
  into a plugin happen on its worker; the UI thread only enqueues. Events are delivered
  in order.
- **Lifecycle (owner):** a plugin's back end runs while a DCS mission runs, if the
  plugin is assigned to a kneeboard, meaning one of its tab types is a tab in the active
  profile. It starts at mission start (`dcs/SimulationStart`) and stops at mission end.
  - Mission end is the new `dcs/SimulationStop` event (5.7), or 30 s with no DCS state
    events (DCS crashed or was killed), or app exit. The builder verifies that a paused
    mission keeps sending state, or else excludes pauses from the 30 s rule.
  - One instance per plugin, however many tabs of it exist; it runs whether or not its
    tab is currently shown.
  - During a mission, adding the plugin's first tab (or switching to a profile that has
    one) starts it; removing its last tab (or switching away) stops it.
  - Between missions the back end is not running: `SendToPluginBackend` rejects with
    "not running", and pages get `pluginBackendStarted` and `pluginBackendStopped`
    events (5.6) so they can, for example, send a fuel plan entered before the flight.
  - No per-plugin enable setting or plugins settings page is needed: removing the tab
    is how a user turns a plugin off.
  - State across missions lives only in `storage.plugin-dir`.
- **Memory:** 64 MiB of linear memory per plugin (`Store::limiter`, `StoreLimits`). A
  failed grow traps.
- **CPU:** epoch interruption, ticked by one host thread every 10 ms. Each call into the
  plugin may run 100 ms of plugin code. Time spent waiting in host I/O (HTTP, file) does
  not count; the builder implements that (for example by resetting the deadline around
  host calls). Exceeding the budget traps.
- **Queue:** 256 events. On overflow, the oldest `SelfData`, `MissionTime` and `on-timer`
  events are dropped first (each supersedes the previous one); page requests are never
  dropped silently: if they cannot be queued, the page's promise rejects with "busy".
- **Timer:** minimum interval 100 ms; default off.
- **HTTP:** HTTPS to the listed hosts only; plain HTTP only to `localhost` or
  `127.0.0.1` if listed. 10 s timeout, 8 MiB response cap, no redirects to unlisted
  hosts.
- **Storage:** `%LocalAppData%\OpenKneeboard\PluginData\<IDHash>\` (my call), separate
  from the install directory so updates keep data. Preopened as `/data`; WASI blocks
  `..` escapes. No disk quota in 1.0 (risk, Section 8).
- Constants live in one place in `okb-plugin-host`.

### 5.5 Permissions and install UX

- The install dialog for a plugin with a component lists each requested permission in
  plain words, with the HTTP host names, under the plugin name and author. The user
  chooses Install or Cancel; there is no partial grant (my call).
- Update: the dialog lists only permissions that are new since the approved set. If
  none are new, the existing update dialog is used.
- Approvals are stored in app settings as plugin ID plus the approved permission set
  (new optional field). A plugin whose declared set is not covered by its approval
  (registry plugins, or a manual file change) is not started; its tabs show an
  "approval needed" state with an Approve button that opens the same dialog.
- `v1.json` plugins: dialogs and behavior unchanged.

### 5.6 Page bridge (CEF)

- New JS API, available only in tabs of a plugin with a running component and
  `ui.tab`: `OpenKneeboard.SendToPluginBackend(message: any): Promise<any>`, and a
  `pluginBackendMessage` event, plus `pluginBackendStarted` and `pluginBackendStopped`
  (with the reason: mission ended, or stopped by a fault).
- Path: renderer `okbjs/SendToPluginBackend` → `ChromiumPageSource::Client`
  `OnProcessMessageReceived` → `okb-plugin-ffi` enqueue (plugin ID, `mBrowserId`, JSON)
  → worker calls `on-page-message` → result returned on the app dispatcher →
  `SendJSAsyncResult`. Pushes from `ui.post-to-page` go out as `okbEvent/apiEvent`
  to the matching browser.
- The FFI never calls back into C++ on the plugin worker thread with app locks held;
  results are posted to the dispatcher queue.

### 5.7 DCS data (`sim.dcs.read`)

- The host subscribes to `APIEventServer`'s `evAPIEvent` and forwards these `dcs/`
  events to plugins with the permission: `Aircraft`, `Terrain`, `SelfData`, `Bullseye`,
  `Origin`, `Mission`, `MissionTime`, `SimulationStart`, `Message`, plus the new
  `FuelState` and `Route` below. Payloads are forwarded as received.
- Not forwarded: `InstallPath`, `SavedGamesPath` (local file system paths; plugins have
  no use for them and they reveal user folder names).
- `Mission` is reduced to the mission file name without its directory (my call, from
  the builder check: the hook sends a full local path, which reveals user folder names,
  and plugins cannot open it anyway). Mission content such as waypoints comes from
  `Route`.
- **Hook changes** (`src/dcs-hook/OpenKneeboardDCSExt.lua`, inside `sendState()`):
  - `FuelState`: from `LoGetEngineInfo()` (`fuel_internal`, `fuel_external`), sent with
    the existing 0.5 s state.
  - `Route`: from `LoGetRoute()` (current waypoint list), sent when it changes.
  - `SimulationStop`: from the hook's `onSimulationStop` callback (the hook has
    `onSimulationStart` at line 191 but no stop handler today). Drives mission end (5.4).
    The app does not otherwise depend on it, so older hooks without it fall back to the
    30 s silence rule.
  - The builder verifies both calls are available from the hook's environment and
    records fuel units for at least two modules. If DCS or a server's export settings
    block a call, the event is simply not sent.
- New event payloads are documented with the contract.

### 5.8 Failure handling

- A trap (panic, memory, CPU budget, invalid call) stops that plugin: its instance is
  dropped, its queue cleared, pending page promises reject with "plugin stopped".
- The plugin's tabs show a "plugin stopped: <reason>" state (using the existing in-tab
  error rendering, like `PluginTab`'s `PluginNotFound`), and the event is logged.
- A stopped plugin stays stopped for the rest of that mission; it starts again at the
  next mission start, or when the user reloads its tab. No automatic restart within a
  mission (my call: a crash loop would waste CPU every frame).
- A plugin that fails install-time validation is never installed.

### 5.9 Samples

Under `plugins/samples/`, each a Rust guest (target `wasm32-wasip2`, added to
`rust-toolchain.toml`) plus an HTML front end, packaged as `.OpenKneeboardPlugin`.
Built in CI; not installed by default (my call).

- **Moving map:** own-ship position and heading (`SelfData`), route waypoints (`Route`),
  bullseye, grid and scale. Vector drawing only; no default tile server (licensing). The
  page may load tiles from a user-entered URL itself, as any web tab can today.
  Permissions: `ui.tab`, `sim.dcs.read`, `storage.plugin-dir` (settings).
- **Fuel ladder:** the user enters planned fuel per waypoint; the back end tracks
  `FuelState` against the plan, keeps history in storage across tab switches, and the
  page shows ahead or behind. Permissions: `ui.tab`, `sim.dcs.read`,
  `storage.plugin-dir`.
- **Flight log:** records sortie start and end, aircraft and periodic position to
  storage; the page lists sorties. Permissions: `ui.tab`, `sim.dcs.read`,
  `storage.plugin-dir`.
- None of the samples need `net.http`; it is covered by host tests and an example in
  the contract docs.

### 5.10 Documentation

`docs/api/web-dashboards/plugins-v2.md` (or a sibling page): manifest, the WIT file,
permissions, limits, the JS bridge, DCS event payloads, building a component in Rust,
packaging. The v1 page links to it.

## 6. Testing

- **Host (Rust, nextest):** small test components (WAT or tiny guest crates) that
  - allocate past the memory cap → trapped, plugin stopped, host fine;
  - loop forever → trapped within the CPU budget;
  - panic → contained;
  - import an undeclared interface → refused at validation;
  - open `/data/../x` → refused;
  - HTTP to an unlisted host → refused; listed host via a local test server → allowed;
  - event ordering and queue overflow rules;
  - a hung plugin does not delay another plugin.
- **C++ (GoogleTest):** `v2.json` parsing and round-trip, `v1.json` unchanged,
  approval coverage rules, the FFI start/stop/enqueue path.
- **Manual (checklist in the docs):** install each sample; approve dialog text; bridge
  round trip; DCS session with moving map, fuel ladder and flight log; kill a plugin
  (test component) and see the tab state; v1 plugin still works.

## 7. Left to the builder

- Exact WIT names, the wasmtime version, sync vs async wasmtime.
- How the CPU budget excludes host I/O time.
- Install dialog wording and layout.
- Sample UI design.
- Suggested split into sub-phases (for example 3a host, manifest and permissions;
  3b bridge, DCS data and hook; 3c samples and docs).

## 8. Risks

- Running untrusted code in the app process relies on wasmtime's sandbox; a host bug
  can crash the app (not the game). Mitigation path: Section 4, option 2.
- No disk quota: a plugin can fill disk under `/data`. Revisit if abused.
- DCS export restrictions on multiplayer servers can block `SelfData`, `FuelState` or
  `Route`.
- wasmtime adds several MB to the app binary and build time.

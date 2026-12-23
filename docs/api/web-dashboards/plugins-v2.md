---
parent: Web Dashboards
---

# Plugin back ends (v2)
{: .no_toc }

**THIS IS AN EXPERIMENTAL FEATURE** and may change between any two versions without notice; feedback and questions are very welcome in `#code-talk` [on Discord](https://go.openkneeboard.com/Discord).

Like v1 plugins, it does not need to be explicitly enabled - creating or installing a plugin is sufficient opt-in.

## Table of Contents
{: .no_toc, .text-delta }

1. TOC
{:toc}

## Overview

A v2 plugin adds a **back end** to a plugin: a WebAssembly component that runs inside OpenKneeboard. Its tab pages talk to it, and it can read DCS data. Everything else (tab types, IDs, versions, `plugin://` pages) works as in [v1 plugins](./plugins.md); read that page first.

Back ends run on x64 builds only.

When a back end runs:

- A back end runs while a DCS mission runs, if at least one of its apps is on a kneeboard.
- It starts only if the user has approved its permissions. Otherwise its app shows "This plugin needs your approval before it can run."
- A mission starts on `SimulationStart`, or on the first `MissionTime` above 0 when OpenKneeboard starts mid-mission. It ends on `SimulationStop`, after 30 seconds with no DCS events (unless paused), or when OpenKneeboard exits.
- A new `SimulationStart` during a mission is a restart: the back end stops with reason `missionEnded`, then starts again.
- When a back end starts mid-mission, it first gets the latest value of each forwarded DCS event (except `Message`), then live events.
- At app exit, OpenKneeboard waits up to 3 seconds for back ends to stop, so `stop()` can flush files.
- One thread per back end makes every call, one at a time. Calls never overlap.

## The `v2.json` file

A v2 plugin is a `.OpenKneeboardPlugin` zip that contains `v2.json` instead of `v1.json`. It has the same fields as `v1.json`, plus these:

```ts
{
    "Component": { "Path": string },
    "Permissions": {
        "UITab" ?: boolean,
        "StoragePluginDir" ?: boolean,
        "NetHttp" ?: { "Hosts": [string] },
        "SimDcsRead" ?: boolean
    }
}
```

- `Component.Path` is a relative path to the `.wasm` file inside the zip. It may not be empty, absolute, or contain `..`.
- A permission that is missing or `false` is off.
- `NetHttp.Hosts` is a list of plain host names, such as `api.example.com`. No scheme, port or wildcard; no duplicates; at most 32.
- `Metadata` must be filled in, and at least one tab type ID must start with `<ID>;`, as in v1.

Example:

```json
{
  "ID": "6b679039-8f84-42f7-89bb-3c798aa33c18",
  "Metadata": {
    "PluginName": "Moving Map (sample)",
    "PluginReadableVersion": "1.1",
    "PluginSemanticVersion": "1.1.0",
    "OKBMinimumVersion": "1.13",
    "Author": "OpenKneeboard samples"
  },
  "Component": { "Path": "plugin.wasm" },
  "Permissions": {
    "UITab": true,
    "SimDcsRead": true
  },
  "TabTypes": [
    {
      "ID": "6b679039-8f84-42f7-89bb-3c798aa33c18;map",
      "Name": "Moving Map",
      "Glyph": "\uE707",
      "Implementation": "WebBrowser",
      "ImplementationArgs": {
        "URI": "plugin://index.html",
        "InitialSize": { "Width": 1024, "Height": 1024 }
      },
      "Settings": [
        {
          "ID": "tileUrl",
          "Name": "Tile server URL",
          "Description": "An https: server on the internet. {z}, {x} and {y} are filled in. Leave empty for a plain grid.",
          "Type": "Text",
          "Default": ""
        },
        {
          "ID": "zoom",
          "Name": "Zoom when opened",
          "Type": "Choice",
          "Default": "50",
          "Choices": [
            { "Value": "25", "Name": "Close" },
            { "Value": "50", "Name": "Medium" },
            { "Value": "100", "Name": "Far" }
          ]
        },
        {
          "ID": "grid",
          "Name": "Grid spacing",
          "Type": "Choice",
          "Default": "10000",
          "Choices": [
            { "Value": "5000", "Name": "5 km" },
            { "Value": "10000", "Name": "10 km" },
            { "Value": "20000", "Name": "20 km" },
            { "Value": "50000", "Name": "50 km" }
          ]
        }
      ]
    }
  ]
}
```

`Settings` is described in [Settings](#settings).

If a folder or zip holds both `v1.json` and `v2.json`, OpenKneeboard uses `v2.json`. `OKBMinimumVersion` works as in v1; the samples use `"1.13"`, which is the first version with `GetUnits()` (see [Units](#units)) and with [settings](#settings).

A plugin without a component (`v1.json`, or `v2.json` with no `Component`) installs and behaves as before.

### Settings

*This requires OpenKneeboard v1.13 and above; set `OKBMinimumVersion` to at least `"1.13"`.*

A tab type can declare settings. OpenKneeboard shows them on the app's page, in the order of the manifest, saves what the user picks, and gives the values to your page. This works with or without a `Component`. In `v2.json`, an entry in `TabTypes` may have:

```ts
"Settings" ?: [{
    "ID": string,              // unique within the tab type
    "Name": string,
    "Description" ?: string,   // shown below the setting
    "Type": "Text" | "Choice",
    "Default": string,
    "Choices" ?: [{ "Value": string, "Name": string }] // required for "Choice"
}]
```

- At most 32 settings per tab type.
- A text value has at most 2,048 characters. Longer text isn't saved.
- The default of a `Choice` must be one of its values, and two choices can't have the same value.
- Every value is a string, also if it's a number to you.
- A plugin that breaks these rules can't be installed; the message names the setting.
- Names and descriptions are shown as plain text, cut to 100 characters.

Values belong to one app in one profile, so two apps of the same plugin can have different ones. OpenKneeboard saves only what differs from the default: if an update changes a default, users who never changed the setting get the new one. A saved value that no longer fits its setting is ignored, and the default is used.

Pages read them with this API, which has types in `data/OpenKneeboard.d.ts`:

```js
let settings = null;

// Subscribe first, so that a change during the wait isn't lost.
OpenKneeboard.addEventListener("appSettingsChanged", (ev) => {
  settings = ev.detail;
});
const initial = await OpenKneeboard.GetAppSettings();
settings ??= initial; // { "tileUrl": "", "zoom": "50", "grid": "10000" }
```

- `GetAppSettings()` resolves to every setting the tab type declares, by ID, including those with their default value. It always returns the current values. Without `Settings` it's an empty object. In a page that isn't a plugin app it rejects with "This page is not a plugin app".
- `appSettingsChanged` is sent to every open page of that app after a change, with the same object as its `detail`. Apps of the same plugin don't get each other's changes. The page isn't reloaded.
- Pages can't change settings.
- Only your own page can use this; see [Your own page](#your-own-page).
- Back ends don't get them. If yours needs a value, send it in a message from the page.

Treat text values as untrusted: the user can type anything. Show them with `textContent`, not `innerHTML`, and check a URL with `new URL()` before you use it. The moving map sample does that in `plugins/moving-map/web/tile-url.js`.

### Zip file names

Plugins with a component must use strict names, or the whole zip is refused:

- Each path segment starts with an ASCII letter, digit, `_` or `-`, and then holds only ASCII letters, digits, `_`, `-`, `.` and spaces.
- No segment ends in a dot or space, or is a Windows device name such as `CON` or `LPT1`.
- No empty, `.` or `..` segments.
- No two entries may differ only by case.

See [Plugin host](../../internals/plugin-host.md) for the full rules.

## Permissions

Without a permission, the matching host functions are not linked. A component that imports one it did not declare is refused at install time.

| Permission | What the plugin can do | Text in the install dialog |
|---|---|---|
| `UITab` | Exchange messages with its own kneeboard pages. | Exchange messages with its own kneeboard pages |
| `StoragePluginDir` | Read and write files in its own data folder, seen as `/data`. | Store its own files on this computer |
| `NetHttp` | Make HTTP requests to the listed hosts only (`wasi:http`). | Connect to: the host list |
| `SimDcsRead` | Receive aircraft, position, fuel, route and message events from DCS. | Read your aircraft, position, fuel, route and messages from DCS |

Install and update behavior:

- Installing shows "Install Plugin?" with the plugin name, the author, and "This plugin will be able to:" followed by the lines above. Cancel installs nothing.
- A plugin that asks for nothing shows "This plugin doesn't ask for any permissions."
- Installing stores the approval. A back end never runs with more than was approved.
- An update that asks for the same or fewer permissions shows no extra section, and the stored approval narrows to what the update declares.
- An update that asks for more permissions shows "This update also asks to:" with only the new lines.
- If the approval is missing or too small, the app shows an approval banner with "Approve...". Approving stores the declared permissions.

## The WIT contract

The back end is a component for this world. The contract is `openkneeboard:plugin@1.0.0`. Later minor versions only add interfaces and functions. Messages and event payloads are JSON text.

```wit
// OpenKneeboard plugin contract, version 1.0.0.
//
// Later minor versions only add interfaces and functions. Messages and event
// payloads are JSON text. Standard WASI interfaces are linked by the host, not
// declared here. Always linked: `wasi:io` (error, poll, streams),
// `wasi:clocks` (wall-clock, monotonic-clock), `wasi:random/random`, and
// `wasi:cli` stdin (empty), stdout and stderr (to the plugin log),
// environment (empty), exit and the terminal-* interfaces (no terminal). With
// a permission: `wasi:filesystem` (storage.plugin-dir) and
// `wasi:http/outgoing-handler` (net.http).
package openkneeboard:plugin@1.0.0;

/// Always linked.
interface host {
  enum log-level {
    debug,
    info,
    warn,
    error,
  }

  log: func(level: log-level, message: string);
  /// Interval in milliseconds; 0 turns the timer off. The host enforces a minimum.
  set-timer-interval: func(ms: u32);
  /// Wall-clock time, milliseconds since the Unix epoch.
  now-ms: func() -> u64;
}

/// Linked only with permission `ui.tab`.
interface ui {
  /// The CEF browser identifier of a page, valid while that page is open.
  type page-id = u64;

  post-to-page: func(page: page-id, message: string);
  post-to-all-pages: func(message: string);
  pages: func() -> list<page-id>;
}

/// The full contract a plugin component targets.
world plugin {
  import host;
  import ui;

  export start: func();
  export stop: func();
  export on-page-message: func(page: u64, message: string) -> result<string, string>;
  /// Only called when `sim.dcs.read` is granted.
  export on-dcs-event: func(name: string, payload: string);
  export on-timer: func();
}

/// For plugins that need no pages: no `ui` import.
world plugin-no-ui {
  import host;

  export start: func();
  export stop: func();
  export on-page-message: func(page: u64, message: string) -> result<string, string>;
  export on-dcs-event: func(name: string, payload: string);
  export on-timer: func();
}
```

Use the `plugin` world, or `plugin-no-ui` if the plugin has no `UITab` permission.

Exports (the host calls these):

- `start()`: the back end has loaded. Read your files and set a timer here.
- `stop()`: the back end is about to stop. Flush files here. Events still queued when the back end stops are discarded.
- `on-page-message(page, message)`: a page called `SendToPluginBackend`. Return `ok(reply)`, where the reply must be JSON text, or `err(text)` to reject the page's promise with your text.
- `on-dcs-event(name, payload)`: a forwarded DCS event; see [DCS events](#dcs-events). Only called with `SimDcsRead`.
- `on-timer()`: the timer set with `set-timer-interval` fired.

Imports (you call these):

- `host.log(level, message)`: write to the OpenKneeboard log as `[plugin ...]`. Stdout and stderr go to the log too.
- `host.set-timer-interval(ms)`: 0 turns the timer off. A nonzero value below 100 ms is raised to 100 ms.
- `host.now-ms()`: wall-clock time in milliseconds since the Unix epoch.
- `ui.post-to-page(page, message)`: send a message to one page, by its ID (a CEF browser ID that is valid while the page is open).
- `ui.post-to-all-pages(message)`: send a message to every open page of this plugin.
- `ui.pages()`: the IDs of the open pages.

Standard WASI interfaces are linked by the host; see the comment at the top of the contract. Files appear under `/data` with `StoragePluginDir`. `wasi:http` needs `NetHttp`.

## Limits

These are enforced for each plugin. They come from `rust/crates/okb-plugin-host/src/limits.rs`.

| Constant | Value | Meaning |
|---|---|---|
| `MEMORY_LIMIT_BYTES` | 64 MiB | Linear memory per plugin, summed over all its memories. |
| `EPOCH_TICK` | 10 ms | Period of the host thread that ticks the engine epoch. |
| `CALL_BUDGET` | 100 ms | Plugin code time allowed per call. Host I/O time is excluded. |
| `MAX_HOST_TIME_PER_CALL` | 10.1 s (`HTTP_TIMEOUT` + `CALL_BUDGET`) | Upper bound on the host I/O time that a call may exclude from its budget. |
| `QUEUE_CAPACITY` | 256 | Events queued per plugin. |
| `MIN_TIMER_INTERVAL` | 100 ms | Smallest allowed `set-timer-interval`. |
| `HTTP_TIMEOUT` | 10 s | Timeout for one HTTP request. |
| `HTTP_MAX_RESPONSE_BYTES` | 8 MiB | Largest accepted HTTP response body. |
| `MAX_LOG_BYTES` | 4096 | Largest single log message from a guest's stdout or stderr. |
| `MAX_INSTANCES` | 32 | Core instances per plugin. A component is several core instances. |
| `MAX_MEMORIES` | 4 | Linear memories per plugin. The 64 MiB cap is shared by all of them. |
| `MAX_TABLES` | 8 | Tables per plugin. |
| `MAX_TABLE_ELEMENTS` | 640 | Elements per table. |

## Failure handling and tab states

- If a call runs over its budget, runs out of memory, panics, or fails to start, the plugin has faulted. It stops, and stays stopped for the rest of the mission, through profile switches and tab changes.
- A faulted plugin's app shows "Plugin stopped" with the fault text. It runs again after the user reloads the tab, or at the next mission.
- If the queue is full, a page request is answered "busy". Once the plugin is stopping or stopped, requests are answered "plugin stopped".
- Pages get `pluginBackendStopped` with a reason: `missionEnded`, `removed` (no longer scheduled, or restarted for a reload), `appExit` or `fault`.
- A plugin that is not approved shows the approval banner and does not run.

## The JS bridge

For a plugin with a component and `UITab`, its pages get this API. Types are in `data/OpenKneeboard-Experimental-Plugins.d.ts`.

```js
// Send a message (any JSON value) and wait for the reply.
const reply = await OpenKneeboard.SendToPluginBackend({ type: "hello" });

OpenKneeboard.addEventListener("pluginBackendMessage", (ev) => {
  // ev.detail: the message parsed as JSON, or a string if it isn't JSON
});
OpenKneeboard.addEventListener("pluginBackendStarted", () => {});
OpenKneeboard.addEventListener("pluginBackendStopped", (ev) => {
  // ev.detail: { reason: "missionEnded" | "removed" | "appExit" | "fault", message: string }
});
```

- `SendToPluginBackend` rejects with "not running", "busy", "plugin stopped", "plugin returned invalid JSON", or the text of the plugin's own `err`.
- Replies must be JSON. Falsy replies (`0`, `false`, `null`) arrive as themselves. The native side wraps each reply as `{"reply": value}` and the JS shim unwraps it; you only see this if you call the native request yourself.
- `pluginBackendStarted` is sent when the start is queued. A plugin that fails to start sends it, then `pluginBackendStopped` with reason `fault`. A new or reloaded page gets it again if the back end is already running, and may get it twice if the back end starts at that moment.
- Messages go only to pages of the same plugin.
- A plugin without `UITab`, or without a component, has no `SendToPluginBackend`.

### Your own page

Settings and the back end are only for pages with the same origin (scheme, host and port) as the `URI` of your tab type. If your page goes to another site, that site gets neither: `GetAppSettings()` and `SendToPluginBackend()` reject with "This page is not the plugin's own", and `appSettingsChanged` and the `pluginBackend...` events aren't sent to it. They work again when your page is back; read the settings again on `pageshow`, as the browser may bring the page back without reloading it.

`plugin://` pages of one plugin all have the same origin. If your `URI` is an `http:` or `https:` address that redirects to another origin, use the address where it ends up. A plugin with a back end needs a `URI` with a scheme, and it can't be a `data:` address.

A page in a frame has no `OpenKneeboard` object, not even if it's your own. Pass what it needs with `postMessage()`.

If the user drags out of the page and lets go there, the root element of your page still gets a `click`, at (-1, -1). Ignore it if you handle clicks there.

## DCS events

With `SimDcsRead`, `on-dcs-event` gets these events, and only these: `Aircraft`, `Terrain`, `SelfData`, `Bullseye`, `Origin`, `Mission`, `MissionTime`, `SimulationStart`, `Message`, `FuelState`, `Route`. The DCS hook sends them at most every 0.5 seconds, plus on state changes. `InstallPath`, `SavedGamesPath`, `SimulationStop`, `SimulationPause` and `SimulationResume` never reach plugins.

Payloads are JSON text:

| Event | Payload |
|---|---|
| `Aircraft`, `Terrain` | A JSON string, for example `"F-16C_50"`. |
| `Mission` | A JSON string with the mission file name only, not the path. |
| `SelfData` | `{"Position":{"x":100.5,"y":2000,"z":-50},"LatLongAlt":{"Lat":41.6,"Long":41.6,"Alt":2000},"Heading":1.5708}`. `Position` is in meters in the DCS world frame (`x` north, `z` east). `Alt` is meters, `Heading` is radians. |
| `Bullseye` | `{"x":10,"y":20}`. Note that `y` is the world `z` (east). |
| `FuelState` | `{"fuel_internal":1200.5,"fuel_external":0}`, as `LoGetEngineInfo()` returns them. Units depend on the module. Omitted when engine info is unavailable. |
| `Route` | As `LoGetRoute()` returns it: `{"goto_point":{"world_point":{"x":2,"y":0,"z":2}},"route":[{"world_point":{"x":1,"y":100,"z":1}}, ...]}`. Sent only when it changes. `y` is altitude in meters. |
| `MissionTime` | `{"startTime":..., "secondsSinceStart":12.5, "currentTime":..., "utcOffset":...}`. `currentTime` is `startTime` plus `secondsSinceStart`. |
| `SimulationStart` | `{"missionStartTime":...}` |
| `Origin` | `{"latitude":...,"longitude":...}`: the geographic position of world point (0, 0). |
| `Message` | `{"message":"...","messageType":"radio","missionTime":...}`. `messageType` is `radio`, `show` or `trigger`. `missionTime` is the mission start time plus model time. |

Export restrictions: on a multiplayer server that restricts exports, `LoGetRoute` returns nothing, so `Route` never arrives. Other data may be missing too. Plugins should show a "waiting" state and not treat missing data as an error.

## Units

Back ends work in SI only: meters, meters per second, kilograms and radians. Pages convert.

Pages get the user's unit choice from `GetUnits()` and the `unitsChanged` event; they are described in [Web Dashboards](../web-dashboards.md#getunits). They work in every page that has the OpenKneeboard API. A plugin may keep its own unit choice in its own settings and use that instead.

`FuelState` raw values are in module-specific units: pounds, kilograms or a fraction of capacity. The sample `plugins/common/src/fuel.rs` converts them to kilograms with a table, `FUEL_UNITS`, keyed by the aircraft name exactly as `Aircraft` reports it. The table is empty until the units are recorded in DCS. Until then, an aircraft that is not in the table shows "units unknown" in the fuel ladder. See the Phase 3c checklist in [Plugin host](../../internals/plugin-host.md) for how to record them.

## Building a component in Rust

- Target: `wasm32-wasip2` (`rustup target add wasm32-wasip2`).
- Crate type: `["cdylib", "rlib"]`. The `cdylib` is the component; the `rlib` lets `cargo test` run your logic natively.
- Bindings: `wit-bindgen`, pinned to `=0.64.1` in the samples.
- Keep your logic in plain modules that don't touch the bindings, and put the bindings in a module under `cfg(target_family = "wasm")`. Then `cargo test` works on the host.

```toml
[lib]
crate-type = ["cdylib", "rlib"]

[target.'cfg(target_family = "wasm")'.dependencies]
wit-bindgen = "=0.64.1"
```

```rust
pub mod map; // plain logic, tested natively

#[cfg(target_family = "wasm")]
mod glue {
    wit_bindgen::generate!({
        path: "../../rust/crates/okb-plugin-host/wit",
        world: "plugin",
    });

    struct MovingMap;

    impl Guest for MovingMap {
        fn start() {}
        fn stop() {}
        fn on_page_message(_page: u64, message: String) -> Result<String, String> {
            Ok(message)
        }
        fn on_dcs_event(_name: String, _payload: String) {}
        fn on_timer() {}
    }

    export!(MovingMap);
}
```

Build with `cargo build --release --target wasm32-wasip2`. The component is `target/wasm32-wasip2/release/<crate_name>.wasm`, with dashes in the crate name written as underscores.

## Packaging

The zip has `v2.json`, the component, and your page files at its root:

```
v2.json
plugin.wasm
index.html
app.js
units.js
```

Name the component whatever `Component.Path` says; the samples copy theirs to `plugin.wasm`. Zip the files (not a folder holding them) and rename the zip to `.OpenKneeboardPlugin`. `plugins/package.ps1` does this for every plugin folder in `plugins/` that has a `v2.json`. It builds the components first, then writes `plugins/target/plugins/<name>.OpenKneeboardPlugin`. Use it as a reference.

## Using `net.http`

A plugin with `NetHttp` can call hosts in its `Hosts` list through `wasi:http`. Calls to other hosts fail. A request takes at most 10 seconds and a response body at most 8 MiB. This GET is adapted from the `full` test guest in `rust/test-guests/full`:

```rust
fn fetch(authority: &str, path: &str) -> Result<String, String> {
    use wasi::http::outgoing_handler;
    use wasi::http::types::{Fields, Method, OutgoingRequest, Scheme};

    let request = OutgoingRequest::new(Fields::new());
    request.set_method(&Method::Get).map_err(|()| "method")?;
    request.set_scheme(Some(&Scheme::Https)).map_err(|()| "scheme")?;
    request.set_authority(Some(authority)).map_err(|()| "authority")?;
    request.set_path_with_query(Some(path)).map_err(|()| "path")?;
    let future = outgoing_handler::handle(request, None).map_err(|e| format!("{e:?}"))?;
    future.subscribe().block();
    let response = future
        .get()
        .ok_or("no response")?
        .map_err(|()| "response taken")?
        .map_err(|e| format!("{e:?}"))?;
    let body = response.consume().map_err(|()| "consume")?;
    let stream = body.stream().map_err(|()| "stream")?;
    let mut bytes = Vec::new();
    while let Ok(chunk) = stream.blocking_read(65536) {
        bytes.extend_from_slice(&chunk);
    }
    Ok(format!("{} {} bytes", response.status(), bytes.len()))
}
```

It needs the `NetHttp` permission with the host listed: `"NetHttp": { "Hosts": ["api.example.com"] }`. Host I/O time does not count against the 100 ms call budget, but it is bounded. The loop above stops at the first error, which includes the end of the body.

## The samples

Three sample plugins live in `plugins/`. Each is a Rust back end with an HTML front end. They ask for `UITab` and `SimDcsRead`, and those that save files also for `StoragePluginDir`. They need no `net.http`, and use no default tile server. They are not installed by default.

| Sample | Source | Shows |
|---|---|---|
| Moving Map | `plugins/moving-map/` | Own ship, route and bullseye on a canvas, from `SelfData`, `Route` and `Bullseye`. Has [settings](#settings) for the tile server, zoom and grid, and needs no storage of its own. Tiles are only loaded over `https:` from the internet: OpenKneeboard's browser doesn't let plugin pages reach this computer or the home network, and such a request never ends. The tile backdrop is approximate: a fixed zoom of 10 that doesn't follow the scale. |
| Fuel Ladder | `plugins/fuel-ladder/` | Planned fuel per waypoint against the actual total, from `FuelState` and `Route`. Keeps its plan through tab switches. A plan isn't tied to an aircraft. |
| Flight Log | `plugins/flight-log/` | Records each sortie's track and lists the sorties. A back-end restart in the middle of a mission starts a new sortie. |

Shared code is in `plugins/common/` (DCS payload parsers, file storage, fuel units, and the page-side `units.js`). `plugins/` is its own Cargo workspace, not part of `rust/`.

Get them from the CI artifact `sample-plugins` (one `.OpenKneeboardPlugin` per sample), or build them with `plugins/package.ps1`.

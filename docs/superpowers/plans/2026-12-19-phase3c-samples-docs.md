# Phase 3c: Units Setting, Sample Plugins and Plugin Author Docs Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Ship three sample plugins (moving map, fuel ladder, flight log) and the plugin author docs, on top of a new app-wide units setting that every web page can read.

**Architecture:** `UnitsSettings` joins `AppSettings`, gets a Units page in Settings, and reaches pages through `OpenKneeboard.GetUnits()` plus a `unitsChanged` event. The samples are a separate wasm32-wasip2 Cargo workspace in `plugins/`, one folder per plugin. Shared parsing, conversion and storage code lives in the `sample-common` crate in `plugins/common/`, and each sample keeps its logic in plain modules that are tested natively, with the WIT glue compiled only for wasm. Back ends work in SI units (meters, m/s, kg). Pages convert for display with a shared `units.js` that follows the app setting only (the samples have no overrides).

**Tech Stack:** C++23 / C++/WinRT (app-common, app-winui3), CEF process messages, GoogleTest. Rust 1.99.1, wit-bindgen `=0.64.1`, serde/serde_json, target `wasm32-wasip2`. Plain HTML, JS and canvas. PowerShell (packaging), GitHub Actions. Jekyll docs.

**Spec:** `docs/superpowers/specs/2026-12-16-phase3-plugin-host-design.md` (5.9 samples, 5.10 docs, 6 manual testing). The units setting was added in review on 2026-12-19: it is one app-wide setting, any plugin may override it in its own settings, and the samples use it without overrides.

## Global Constraints

- US English in code comments, docs, UI text and commit messages. UI text goes through `_()`.
- The WIT contract stays `openkneeboard:plugin@1.0.0`: there are no WIT changes in this phase. Units reach pages only, through the JS API.
- Units JS shape, exactly: `{"distance": "nm"|"km"|"mi", "altitude": "ft"|"m", "speed": "kt"|"kmh"|"mph", "fuel": "lb"|"kg"}`. The defaults are `nm`, `ft`, `kt` and `lb`. The settings JSON uses the same codes under the key `Units`.
- `GetUnits()` and `unitsChanged` work on every page that has the OpenKneeboard API (plugin tabs v1 and v2, and web dashboards). They are not experimental, so they go in `data/OpenKneeboard.d.ts`.
- Back ends send SI values only (meters, m/s, kg, radians). Pages convert.
- Samples (spec 5.9): Rust guests for `wasm32-wasip2`, with HTML front ends, packaged as `.OpenKneeboardPlugin`. They are built in CI and **not** installed by default, they need no `net.http`, and they use no default tile server.
- Sample permissions are exactly `UITab`, `SimDcsRead` and `StoragePluginDir`. `OKBMinimumVersion` is `"1.13"`. Each sample's `ID` is a UUID generated once by the implementer and written into its `v2.json`. Per `plugins.md`, an ID may not reference openkneeboard.com, fredemmott.com or GitHub user names.
- Layout: each plugin sits directly in `plugins/<plugin name>/` (`plugins/moving-map/`, `plugins/fuel-ladder/`, `plugins/flight-log/`), with no `samples` subfolder. Shared code is in `plugins/common/`. `plugins/Cargo.toml` is its own workspace, not a member of `rust/Cargo.toml`. `plugins/rust-toolchain.toml` is a byte-for-byte copy of `rust/rust-toolchain.toml`, and CI fails if they differ.
- Settings JSON stays backward compatible: a settings file without `Units` loads as the defaults.
- Stage files by explicit path. Never commit `build-tests/`, `build-tests-32/`, `build-tests-configure.log`, `.superpowers/` or `target/`.
- Commit messages end with:
  `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`
- Gates: C++: `cmake --build build-tests --config Debug --target OpenKneeboard-App-WinUI3 OpenKneeboard-Tests`, then `ctest --test-dir build-tests -C Debug` (don't run them while the app is running). Rust (in `rust/`): `cargo fmt --check`, `cargo clippy --all-targets`, `cargo nextest run`. Samples: `cargo fmt --check --manifest-path plugins/Cargo.toml`, `cargo test --manifest-path plugins/Cargo.toml`, `cargo build --release --target wasm32-wasip2 --manifest-path plugins/Cargo.toml`.

## Review Focus

1. **Units changed while a plugin tab is open:** the page must redraw in the new units with no reload. Each sample page listens for `unitsChanged` (Tasks 5-7), and Task 3 checks the event reaches every open browser of a page source, including page-based clients with more than one view.
2. **A page reloaded (F5) after the units changed:** it must show the new units, not the units from when the browser was created. That is why `GetUnits` is a native request, not init data. This is checked in Task 3.
3. **DCS export restrictions on multiplayer servers** (`SelfData`, `FuelState` or `Route` never sent): the samples must show a "no data" state, not crash or show zeros as data. Logic tests in Tasks 5-7 feed a mission with none of those events.
4. **A fuel reading from a module whose units are unknown:** the fuel ladder must not pass raw numbers off as kg or lb. Task 6 test: an unknown aircraft gives `fuelUnitsKnown: false`, and the page labels the values.
5. **The flight log at mission end and at app exit:** the sortie must be written in `stop()`. A restart (`SimulationStart` while running) must close one sortie and open the next, never merge them. Task 7 tests.

---

## File Structure

- `src/app/app-common/include/OpenKneeboard/UnitsSettings.hpp`, `src/app/app-common/UnitsSettings.cpp`: units enums, JSON, the JS shape.
- `src/app/app-common/include/OpenKneeboard/AppSettings.hpp`, `AppSettings.cpp`: `mUnits` field.
- `src/app/app-common/include/OpenKneeboard/KneeboardState.hpp`, `KneeboardState.cpp`: `evUnitsChangedEvent`.
- `src/app/app-winui3/UnitsSettingsPage.{idl,xaml,xaml.h,xaml.cpp}`, `SettingsPage.xaml`, `SettingsPage.xaml.cpp`, `src/app/app-winui3/CMakeLists.txt`: Settings UI.
- `src/app/app-common/PageSource/ChromiumPageSource.cpp`, `ChromiumPageSource_Client.{hpp,cpp}`, `data/OpenKneeboardAPI.js`, `data/OpenKneeboard.d.ts`: JS API.
- `src/tests/UnitsSettings_test.cpp`, `src/tests/CMakeLists.txt`: C++ tests.
- `plugins/Cargo.toml` (workspace), `plugins/rust-toolchain.toml`, `plugins/common/` (the `sample-common` rlib, plus `web/units.js`), `plugins/package.ps1`.
- `plugins/{moving-map,fuel-ladder,flight-log}/`: `Cargo.toml`, `src/lib.rs` (wasm-only glue), `src/<logic>.rs`, `v2.json`, `web/index.html`, `web/app.js`.
- `rust/crates/okb-plugin-host/tests/samples.rs`, `tests/common/mod.rs`: host-level sample tests.
- `.github/workflows/ci.yml`: samples build, test and artifacts.
- `docs/api/web-dashboards/plugins-v2.md` (new), `docs/api/web-dashboards/plugins.md`, `docs/api/web-dashboards.md`, `docs/internals/plugin-host.md`.

---

### Task 1: `UnitsSettings` in `AppSettings`

**Files:**
- Create: `src/app/app-common/include/OpenKneeboard/UnitsSettings.hpp`, `src/app/app-common/UnitsSettings.cpp`, `src/tests/UnitsSettings_test.cpp`
- Modify: `AppSettings.hpp` (add `UnitsSettings mUnits {};`), `AppSettings.cpp` (add `mUnits` to `OPENKNEEBOARD_DEFINE_SPARSE_JSON(AppSettings, ...)`), `src/app/app-common/CMakeLists.txt` (add `UnitsSettings.cpp` to the target that builds `AppSettings.cpp`), `src/tests/CMakeLists.txt` (test file, plus `../app/app-common/UnitsSettings.cpp` next to `AppSettings.cpp`)

**Interfaces:**
- Produces:
  - `enum class DistanceUnit { NauticalMiles, Kilometers, StatuteMiles };` with JSON `"nm"`, `"km"`, `"mi"`
  - `enum class AltitudeUnit { Feet, Meters };` with `"ft"`, `"m"`
  - `enum class SpeedUnit { Knots, KilometersPerHour, MilesPerHour };` with `"kt"`, `"kmh"`, `"mph"`
  - `enum class FuelUnit { Pounds, Kilograms };` with `"lb"`, `"kg"`
  - `struct UnitsSettings { DistanceUnit mDistance {NauticalMiles}; AltitudeUnit mAltitude {Feet}; SpeedUnit mSpeed {Knots}; FuelUnit mFuel {Pounds}; bool operator==(const UnitsSettings&) const noexcept = default; };` with `OPENKNEEBOARD_DECLARE_SPARSE_JSON(UnitsSettings)`. The JSON keys are `Distance`, `Altitude`, `Speed`, `Fuel`.
  - `nlohmann::json ToJSAPI(const UnitsSettings&);` always returns all four keys (`distance`, `altitude`, `speed`, `fuel`), unlike the sparse settings JSON.

- [ ] **Step 1: Write the failing tests** in `UnitsSettings_test.cpp`:

```cpp
TEST(UnitsSettings, DefaultsToJSAPI) {
  EXPECT_EQ(ToJSAPI(UnitsSettings {}),
    (nlohmann::json {{"distance", "nm"}, {"altitude", "ft"}, {"speed", "kt"}, {"fuel", "lb"}}));
}
TEST(UnitsSettings, NonDefaultRoundTrip) {
  const UnitsSettings v {DistanceUnit::Kilometers, AltitudeUnit::Meters, SpeedUnit::KilometersPerHour, FuelUnit::Kilograms};
  EXPECT_EQ(nlohmann::json(v).get<UnitsSettings>(), v);
  EXPECT_EQ(ToJSAPI(v), (nlohmann::json {{"distance", "km"}, {"altitude", "m"}, {"speed", "kmh"}, {"fuel", "kg"}}));
}
TEST(UnitsSettings, OldAppSettingsLoadDefaults) {
  // An AppSettings JSON from before this phase: no "Units" key.
  const auto app = nlohmann::json {{"LastRunVersion", "1.12.0"}}.get<AppSettings>();
  EXPECT_EQ(app.mUnits, UnitsSettings {});
}
TEST(UnitsSettings, UnknownCodeFallsBackToDefault) {
  const auto v = nlohmann::json {{"Distance", "furlongs"}}.get<UnitsSettings>();
  EXPECT_EQ(v.mDistance, DistanceUnit::NauticalMiles);
}
TEST(UnitsSettings, AppSettingsRoundTrip) {
  AppSettings app;
  app.mUnits.mFuel = FuelUnit::Kilograms;
  EXPECT_EQ(nlohmann::json(app).get<AppSettings>().mUnits.mFuel, FuelUnit::Kilograms);
}
```

- [ ] **Step 2: Run** `cmake --build build-tests --config Debug --target OpenKneeboard-Tests`. Expect a build failure (missing header): RED.
- [ ] **Step 3: Implement.** Use `NLOHMANN_JSON_SERIALIZE_ENUM` with the default first, as `OpenXRLayerImplementation` does (an unknown string maps to the first entry). Define the struct JSON with `OPENKNEEBOARD_DEFINE_SPARSE_JSON(UnitsSettings, mDistance, mAltitude, mSpeed, mFuel)`.
- [ ] **Step 4: Run** `ctest --test-dir build-tests -C Debug -R UnitsSettings`. Expect all PASS. Then run the full C++ gates.
- [ ] **Step 5: Commit** the listed files: `feat(settings): app-wide units setting`.

### Task 2: Units page in Settings, and the change event

**Files:**
- Create: `src/app/app-winui3/UnitsSettingsPage.idl`, `UnitsSettingsPage.xaml`, `UnitsSettingsPage.xaml.h`, `UnitsSettingsPage.xaml.cpp` (copy the structure of `AdvancedSettingsPage`)
- Modify: `src/app/app-winui3/CMakeLists.txt` (register the page the same way as `AdvancedSettingsPage`, line 14), `SettingsPage.xaml` (a `SettingsSubpageData` entry `x:Name="UnitsItem"`, `Title="Units"`, description "Units for distance, altitude, speed and fuel in plugins and web dashboards", placed after Input), `SettingsPage.xaml.cpp` (`IT(Units)`), `KneeboardState.hpp`, `KneeboardState.cpp`

**Interfaces:**
- Consumes: `UnitsSettings`, enums (Task 1).
- Produces: `Event<> KneeboardState::evUnitsChangedEvent;`, emitted by `SetAppSettings` after the lock is released, only when `value.mUnits != old mUnits`.
- Page properties (idl, `UInt8` indices into the enum order of Task 1): `DistanceUnit`, `AltitudeUnit`, `SpeedUnit`, `FuelUnit`. Each setter copies `GetAppSettings()`, changes one field and calls `co_await kneeboard->SetAppSettings(...)`, like `AppWindowViewMode`.

- [ ] **Step 1: Add `evUnitsChangedEvent`** and emit it in `SetAppSettings` (compare before assigning; emit outside the `unique_lock`, inside the `EventDelay` scope).
- [ ] **Step 2: Build the page:** four `ComboBox`es headed "Distance", "Altitude", "Speed" and "Fuel". The items are, in enum order: "Nautical miles", "Kilometers", "Statute miles" / "Feet", "Meters" / "Knots", "Kilometers per hour", "Miles per hour" / "Pounds", "Kilograms". Under them, a caption: "Plugins and web dashboards use these units unless a plugin has its own unit setting."
- [ ] **Step 3: Run** the C++ build gate. Expect success.
- [ ] **Step 4: Manual check:** open Settings > Units, change Fuel to Kilograms, restart the app and see that the choice stayed. In `%LocalAppData%\OpenKneeboard\Settings.json`, the `App` object has `"Units": {"Fuel": "kg"}`. Record the result in the task report.
- [ ] **Step 5: Commit** the listed files: `feat(settings): Units settings page`.

### Task 3: `GetUnits()` and `unitsChanged` for pages

**Files:**
- Modify: `src/app/app-common/PageSource/ChromiumPageSource_Client.hpp` / `.cpp`, `ChromiumPageSource.cpp` (and its header in `PageSource/include/OpenKneeboard/`), `data/OpenKneeboardAPI.js`, `data/OpenKneeboard.d.ts`, `docs/api/web-dashboards.md`

**Interfaces:**
- Consumes: `ToJSAPI` (Task 1), `evUnitsChangedEvent` (Task 2).
- Produces (JS): `OpenKneeboard.GetUnits(): Promise<Units>`, where `Units` is the shape in Global Constraints, and the event `unitsChanged` with `detail: Units`. Task 4 (`units.js`) relies on both.

- [ ] **Step 1: Native request:** `task<JSAPIResult> ChromiumPageSource::Client::GetUnits();` returns `ToJSAPI(kneeboard->GetAppSettings().mUnits)`, or `jsapi_error("Tab no longer exists")` if the page source is gone. Register it with `IMPLEMENT_JS_API(GetUnits)`. It must read the **current** settings on every call, never init data (Review Focus 2).
- [ ] **Step 2: Event:** in `ChromiumPageSource`'s constructor or init, `AddEventListener(mKneeboard->evUnitsChangedEvent, ...)`. The handler sends `SendAPIEvent(browser, "unitsChanged", ToJSAPI(units))` to the primary client's browser and to every client in `PageBasedState::mClients`, skipping any null browser.
- [ ] **Step 3: JS shim:** add `GetUnits() { return this.#AsyncRequest("GetUnits"); }` to `OpenKneeboardAPI` (public, not gated). `unitsChanged` already flows through `#DispatchAPIEvent`.
- [ ] **Step 4: Types and docs:** add the `Units` interface, `GetUnits()` and `unitsChanged` to the `APIEventsMap` in `data/OpenKneeboard.d.ts`. Add a "### GetUnits" section after "### GetVersion" in `docs/api/web-dashboards.md`, with the shape, the defaults and the event, plus one sentence: "Plugins may keep their own unit choice in their own settings and use it instead."
- [ ] **Step 5: Run** the C++ gates. Expect success.
- [ ] **Step 6: Manual check** (record the results): open a web dashboard tab with dev tools (`OpenDeveloperToolsWindow`). `await OpenKneeboard.GetUnits()` returns the defaults. Add a `unitsChanged` listener, change Distance in Settings, and the listener fires with `distance: "km"`. Press F5, then `GetUnits()` returns `km`.
- [ ] **Step 7: Commit** the listed files: `feat(web): GetUnits() and unitsChanged for pages`.

### Task 4: Samples workspace, `sample-common`, `units.js` and packaging

**Files:**
- Create: `plugins/Cargo.toml`, `plugins/rust-toolchain.toml` (copy of `rust/rust-toolchain.toml`), `plugins/common/{Cargo.toml,src/lib.rs,src/dcs.rs,src/fuel.rs,src/storage.rs}`, `plugins/common/web/units.js`, `plugins/package.ps1`, `plugins/.gitignore` (`/target/`: nothing ignores it today)

**Interfaces:**
- Workspace: `resolver = "3"`, `edition = "2024"`, `members = ["common", "moving-map", "fuel-ladder", "flight-log"]`. Add the members as their tasks create them; Task 4 lists only `common`. Workspace deps: `serde = { version = "1", features = ["derive"] }`, `serde_json = "1"`, `wit-bindgen = "=0.64.1"`.
- Produces (`sample_common::dcs`), all `#[derive(Clone, Debug, PartialEq, serde::Serialize)]`, each parser `-> Option<T>` (`None` for JSON that doesn't parse or a missing field):
  - `struct OwnShip { x: f64, z: f64, alt_m: f64, heading_rad: f64, lat: f64, lon: f64 }`; `fn parse_self_data(payload: &str) -> Option<OwnShip>`. This uses `Position.x`, `Position.z`, `LatLongAlt.Alt`, `Heading`, `LatLongAlt.Lat` and `LatLongAlt.Long`.
  - `struct Waypoint { x: f64, z: f64, alt_m: f64 }`; `struct Route { waypoints: Vec<Waypoint>, current: Option<usize> }`; `fn parse_route(payload: &str) -> Option<Route>`. It reads `route[i].world_point.{x,y,z}` (y is altitude) and sets `current` to the index in `route` whose `world_point` equals `goto_point.world_point`.
  - `struct Point { x: f64, z: f64 }`; `fn parse_bullseye(payload: &str) -> Option<Point>`. Mission bullseye `{x, y}` maps to DCS `x` and `z`.
  - `struct FuelRaw { internal: f64, external: f64 }`; `fn parse_fuel_state(payload: &str) -> Option<FuelRaw>`. A missing `fuel_external` is `0.0`.
  - `fn parse_mission_seconds(payload: &str) -> Option<f64>` (`secondsSinceStart`); `fn parse_json_string(payload: &str) -> Option<String>`, for `Aircraft`, `Terrain` and `Mission`.
- Produces (`sample_common::fuel`): `enum FuelUnits { Kilograms, Pounds, Fraction { capacity_kg: f64 } }`; `const FUEL_UNITS: &[(&str, FuelUnits)]` (aircraft name, as in `Aircraft`, mapped to units), empty until Task 9 fills it from recorded values; `fn to_kg(aircraft: &str, raw: f64) -> Option<f64>`, which is `None` for an aircraft not in the table.
- Produces (`sample_common::storage`): `fn read_json<T: DeserializeOwned>(name: &str) -> Option<T>` (from `/data/<name>`; `None` if missing or invalid); `fn write_json<T: Serialize>(name: &str, value: &T) -> std::io::Result<()>` (writes `/data/<name>.tmp`, then renames it over `/data/<name>`); `fn append_line(name: &str, line: &str) -> std::io::Result<()>`. The data directory is the const `DATA_DIR: &str = "/data"`, and the functions take a `&Path` root in a `*_in` variant so they can be tested natively against a temp dir (`read_json_in(root, name)` etc.).
- Produces (`common/web/units.js`, an ES module): `export async function initUnits(onChange)`, which calls `OpenKneeboard.GetUnits()`, stores the result, subscribes to `unitsChanged`, calls `onChange(units)` each time and returns the units. Also `export function distance(m)`, `altitude(m)`, `speed(mps)` and `fuel(kg)`, each returning `{value: number, unit: string}` in the current units, and `export function fuelToKg(value)` (the inverse, used for input). Factors: 1 nm = 1852 m, 1 mi = 1609.344 m, 1 ft = 0.3048 m, 1 kt = 0.514444 m/s, 1 mph = 0.44704 m/s, 1 lb = 0.45359237 kg.
- Produces (`package.ps1`): `param([string]$OutDir = "$PSScriptRoot/target/plugins")`. It builds the workspace (release, wasm32-wasip2), then for each plugin folder under `plugins/` that has a `v2.json` it stages `v2.json`, `plugin.wasm` (copied from `target/wasm32-wasip2/release/<crate_name with _>.wasm`), every file in `<plugin>/web/` and `common/web/units.js`, all at the zip root. It compresses that to `<OutDir>/<plugin>.OpenKneeboardPlugin` and exits non-zero if the cargo build fails.

- [ ] **Step 1: Write the failing tests** (native, in each module's `#[cfg(test)]`). Use these payloads as fixtures:
  - `parse_self_data(r#"{"Position":{"x":100.5,"y":2000,"z":-50},"LatLongAlt":{"Lat":41.6,"Long":41.6,"Alt":2000},"Heading":1.5708}"#)` gives `OwnShip { x: 100.5, z: -50.0, alt_m: 2000.0, heading_rad: 1.5708, lat: 41.6, lon: 41.6 }`. `parse_self_data("null")` and `parse_self_data("{}")` give `None`.
  - `parse_route` on `{"goto_point":{"world_point":{"x":2,"y":0,"z":2}},"route":[{"world_point":{"x":1,"y":100,"z":1}},{"world_point":{"x":2,"y":0,"z":2}}]}` gives two waypoints (the first with `alt_m: 100.0`) and `current: Some(1)`. Without `goto_point`, `current` is `None`.
  - `parse_bullseye(r#"{"x":10,"y":20}"#)` gives `Point { x: 10.0, z: 20.0 }`.
  - `parse_fuel_state(r#"{"fuel_internal":1200.5}"#)` gives `FuelRaw { internal: 1200.5, external: 0.0 }`.
  - `parse_json_string(r#""F-16C_50""#)` gives `Some("F-16C_50")`.
  - `to_kg("NoSuchAircraft", 1.0)` gives `None`.
  - Storage: `write_json_in(tmp, "a.json", &vec![1, 2])` then `read_json_in::<Vec<i32>>(tmp, "a.json")` gives `Some(vec![1, 2])`. A missing file and the file content `"{"` both give `None`. No `a.json.tmp` is left behind.
  - Add `tempfile = "3"` as a dev-dependency.
- [ ] **Step 2: Run** `cargo test --manifest-path plugins/Cargo.toml`. Expect RED (missing items).
- [ ] **Step 3: Implement** the modules with `serde_json::Value` lookups; there is no need for full typed payload structs.
- [ ] **Step 4: Run** the samples gates. Expect PASS. `package.ps1` produces nothing yet (there are no samples): check that it exits 0.
- [ ] **Step 5: Commit** the listed files: `feat(samples): sample workspace, shared parsing, units.js and packaging`.

### Task 5: Moving map sample

**Files:**
- Create: `plugins/moving-map/{Cargo.toml,v2.json,src/lib.rs,src/map.rs,web/index.html,web/app.js}`
- Modify: `plugins/Cargo.toml` (member)

**Interfaces:**
- Consumes: `sample_common::dcs::*`, `storage` (Task 4); `units.js` (Task 4).
- `Cargo.toml`: `crate-type = ["cdylib", "rlib"]`; deps `sample-common`, `serde`, `serde_json`; `wit-bindgen` under `[target.'cfg(target_family = "wasm")'.dependencies]`.
- `lib.rs`: `pub mod map;`, then `#[cfg(target_family = "wasm")] mod glue { wit_bindgen::generate!({ path: "../../rust/crates/okb-plugin-host/wit", world: "plugin" }); ... export!(...) }`. Each later sample's `lib.rs` follows this pattern.
- Produces (`map.rs`): `#[derive(Default, Serialize)] pub struct MapState { own_ship: Option<OwnShip>, route: Option<Route>, bullseye: Option<Point>, settings: MapSettings }`; `#[derive(Clone, Serialize, Deserialize, PartialEq)] pub struct MapSettings { scale_m_per_px: f64 /* default 50.0 */, grid_m: f64 /* default 10_000.0 */, tile_url: Option<String> /* default None */ }`; `impl MapState { pub fn apply(&mut self, name: &str, payload: &str) -> bool /* true if the snapshot changed */; pub fn snapshot(&self) -> String /* JSON: {"type":"state","ownShip":..,"route":..,"bullseye":..,"settings":..} */; pub fn handle_page(&mut self, message: &str) -> Result<String, String>; }`.
- Page protocol: `{"type":"get"}` replies with `snapshot()`. `{"type":"settings","settings":{...}}` replaces the settings, and the glue writes `settings.json` and posts `snapshot()` to all pages. Anything else is `Err("unknown message")`.
- Glue: `start()` loads `settings.json` with `storage::read_json`. `on_dcs_event` calls `apply` and, if it returns true, `ui::post_to_all_pages(snapshot())`. `stop()` does nothing (settings are written when they change).
- Page: a full-window canvas, north-up, centered on own ship. It draws the route polyline and waypoint numbers (highlighting `current`), a bullseye mark, grid lines every `grid_m`, own ship as a heading-oriented triangle, a scale bar labeled with `units.distance()`, and altitude with `units.altitude()`. `+`/`-` buttons change the scale and send `settings`. An optional tile URL input, empty by default, sets `settings.tile_url`. When `tile_url` is set, the page draws `<img>` tiles behind the canvas using `{z}/{x}/{y}` from own-ship lat/lon. With no `ownShip`, it shows "Waiting for DCS position data".

- [ ] **Step 1: Write the failing tests** in `map.rs`:
  - `apply("SelfData", <fixture from Task 4>)` returns true, the snapshot has `ownShip.x == 100.5`, and applying the same payload again returns false.
  - `apply("Route", ...)` then `apply("Bullseye", ...)` puts both in the snapshot.
  - `apply("SelfData", "null")` returns false and keeps the previous `ownShip` (Review Focus 3).
  - A fresh `MapState`'s snapshot has `"ownShip": null` and `"route": null`.
  - `handle_page(r#"{"type":"settings","settings":{"scale_m_per_px":25,"grid_m":5000,"tile_url":null}}"#)` makes the snapshot contain `scale_m_per_px: 25.0`. `handle_page("{}")` gives `Err("unknown message")`.
- [ ] **Step 2: Run** `cargo test -p moving-map --manifest-path plugins/Cargo.toml`. Expect RED.
- [ ] **Step 3: Implement** `map.rs`, the glue, `v2.json` (UUID `ID`; `Metadata.PluginName: "Moving Map (sample)"`; `Component.Path: "plugin.wasm"`; the permissions from Global Constraints; one tab type `"<ID>;map"` with `"WebBrowser"`, `"URI": "plugin://index.html"` and `InitialSize` 1024×1024) and the page.
- [ ] **Step 4: Run** the samples gates and `package.ps1`. Expect PASS and `moving-map.OpenKneeboardPlugin`.
- [ ] **Step 5: Commit** the listed files: `feat(samples): moving map`.

### Task 6: Fuel ladder sample

**Files:**
- Create: `plugins/fuel-ladder/{Cargo.toml,v2.json,src/lib.rs,src/ladder.rs,web/index.html,web/app.js}`
- Modify: `plugins/Cargo.toml` (member)

**Interfaces:**
- Consumes: Task 4 (`parse_*`, `fuel::to_kg`, `storage`), the Task 5 `lib.rs` pattern.
- Produces (`ladder.rs`): `#[derive(Serialize, Deserialize, Default, Clone, PartialEq)] pub struct Plan { pub planned: Vec<Option<f64>> /* per waypoint, in kg or raw units */ }`; `pub struct Ladder { aircraft: Option<String>, route: Option<Route>, fuel_raw: Option<FuelRaw>, plan: Plan, history: Vec<(f64 /* mission s */, f64 /* total fuel */)> }`. Then `impl Ladder`:
  - `pub fn apply(&mut self, name: &str, payload: &str) -> bool`. It handles `Aircraft`, `Route`, `FuelState` and `MissionTime`. It appends to `history` at most once every 30 mission seconds, and a `MissionTime` earlier than the last sample (a restart) clears the history.
  - `pub fn status(&self) -> String`, a JSON `{"type":"status","aircraft":..,"fuelUnitsKnown":bool,"current":Option<usize>,"total":Option<f64>,"planned":Option<f64>,"delta":Option<f64>,"waypointCount":usize,"plan":[..],"history":[[s,fuel],..]}`. `total` is internal + external, converted with `to_kg` when known, otherwise raw. `delta` is `total - plan.planned[current]` when both exist, and positive means ahead.
  - `pub fn handle_page(&mut self, message: &str) -> Result<String, String>`: `{"type":"get"}`, or `{"type":"plan","planned":[..]}` (which replaces the plan).
  - `pub fn saved(&self) -> Saved` and `pub fn restore(&mut self, s: Saved)`, where `#[derive(Serialize, Deserialize)] pub struct Saved { plan: Plan, history: Vec<(f64, f64)> }`.
- Glue: `start()` restores `state.json`. `on_dcs_event` posts `status()` to all pages when it changes. A plan change writes `state.json`, and so does `stop()` (spec 5.9: "keeps history in storage across tab switches").
- Page: a table with one row per waypoint (index, planned fuel input, and ahead or behind for the current row in green or red), plus a small history sparkline. The inputs and display use `units.fuel()` and `units.fuelToKg()` when `fuelUnitsKnown`. Otherwise they show raw numbers under the heading "Fuel units unknown for <aircraft>", without conversion. With no `FuelState`, it shows "Waiting for DCS fuel data".

- [ ] **Step 1: Write the failing tests:**
  - With `Aircraft` `"NoSuchAircraft"`, `FuelState` `{"fuel_internal":1000,"fuel_external":200}`, a two-waypoint `Route` with current 1 and a plan of `[None, Some(1100.0)]`: the status has `fuelUnitsKnown == false`, `total == 1200.0` and `delta == 100.0` (Review Focus 4).
  - With no `FuelState`, the status has `total: null` and `delta: null`.
  - `MissionTime` at 0, 10, 31 and 65 s with fuel present gives 3 history entries (0, 31, 65). A `MissionTime` back at 5 s then clears the history to `[(5, ..)]`.
  - `restore(saved())` round-trips the plan and history.
  - `handle_page(r#"{"type":"plan","planned":[null,900]}"#)` sets the plan.
- [ ] **Step 2: Run** `cargo test -p fuel-ladder --manifest-path plugins/Cargo.toml`. Expect RED.
- [ ] **Step 3: Implement** `ladder.rs`, the glue, `v2.json` (`PluginName: "Fuel Ladder (sample)"`, tab `"<ID>;ladder"`, 800×1200) and the page.
- [ ] **Step 4: Run** the samples gates and `package.ps1`. Expect PASS.
- [ ] **Step 5: Commit** the listed files: `feat(samples): fuel ladder`.

### Task 7: Flight log sample

**Files:**
- Create: `plugins/flight-log/{Cargo.toml,v2.json,src/lib.rs,src/log.rs,web/index.html,web/app.js}`
- Modify: `plugins/Cargo.toml` (member)

**Interfaces:**
- Consumes: Task 4, the Task 5 pattern.
- Produces (`log.rs`): `#[derive(Serialize, Deserialize, Clone, PartialEq, Debug)] pub struct Sortie { pub mission: Option<String>, pub aircraft: Option<String>, pub start_s: f64, pub end_s: f64, pub track: Vec<[f64; 3]> /* x, z, alt_m */ }`; `pub struct FlightLog { current: Option<Sortie>, mission: Option<String>, aircraft: Option<String>, last_sample_s: Option<f64> }`. Then `impl FlightLog`:
  - `pub fn apply(&mut self, name: &str, payload: &str) -> Option<Sortie>`. It returns a **closed** sortie when one ends. `SimulationStart` closes any open sortie (a restart) and opens a new one. `MissionTime` with no open sortie opens one (the mid-mission start) and otherwise updates `end_s`. `SelfData` appends to `track` at most once every 30 mission seconds. `Mission` and `Aircraft` update the fields.
  - `pub fn finish(&mut self) -> Option<Sortie>`, used by `stop()`.
  - `pub fn summaries(sorties: &[Sortie]) -> String`, a JSON `{"type":"sorties","sorties":[{"index","mission","aircraft","start_s","end_s","points"}]}`, newest first.
- Storage: one completed sortie per line in `sorties.jsonl` (`storage::append_line`). The glue appends what `apply` returns and what `finish()` returns in `stop()`. A sortie with an empty track is still written.
- Page protocol: `{"type":"list"}` replies with `summaries(...)` read from `sorties.jsonl` (bad lines are skipped). `{"type":"get","index":n}` replies with that sortie's full JSON, or `Err("no such sortie")`. The glue reads the file on each request. A `{"type":"current"}` request returns the open sortie (or `null`).
- Page: a sortie list (mission, aircraft, duration as mm:ss, distance flown with `units.distance()`, computed in the page from the track) and, on click, the track drawn on a canvas fitted to its bounds. With no sorties, it shows "No sorties recorded yet".

- [ ] **Step 1: Write the failing tests** (Review Focus 5):
  - `Mission` then `Aircraft` then `SimulationStart` then `SelfData` at 0 s and 40 s (with `MissionTime` events) then `finish()` gives one sortie with the mission and aircraft set and two track points.
  - `SimulationStart`, then `MissionTime` 100 s, then `SimulationStart` again: the second start returns the first sortie closed with `end_s == 100.0`, and a new sortie is open.
  - A `MissionTime` of 50 s with no `SimulationStart` opens a sortie with `start_s == 50.0` (the mid-mission start).
  - A mission where `SelfData` is never sent gives a sortie with an empty `track`.
  - `summaries` lists the newest first.
- [ ] **Step 2: Run** `cargo test -p flight-log --manifest-path plugins/Cargo.toml`. Expect RED.
- [ ] **Step 3: Implement** `log.rs`, the glue, `v2.json` (`PluginName: "Flight Log (sample)"`, tab `"<ID>;log"`, 800×1200) and the page.
- [ ] **Step 4: Run** the samples gates and `package.ps1`. Expect PASS and three `.OpenKneeboardPlugin` files.
- [ ] **Step 5: Commit** the listed files: `feat(samples): flight log`.

### Task 8: Host-level sample tests and CI

**Files:**
- Create: `rust/crates/okb-plugin-host/tests/samples.rs`
- Modify: `rust/crates/okb-plugin-host/tests/common/mod.rs`, `rust/crates/okb-plugin-host/Cargo.toml` (dev-deps `serde_json = "1"`, `tempfile = "3"` if they are missing), `.github/workflows/ci.yml`

**Interfaces:**
- Consumes: `Host`, `PluginSpec`, `PluginSink`, `validate_component`, `Permissions` (okb-plugin-host); the three samples.
- Produces (`common`): `pub fn sample(name: &str) -> PathBuf`, which builds `../../../plugins/Cargo.toml` (relative to `CARGO_MANIFEST_DIR`) once per process with the same command and environment scrubbing as `guest()`, into `<CARGO_TARGET_TMPDIR>/samples`, and returns `wasm32-wasip2/release/<name>.wasm`. Factor the shared build into `fn build_once(manifest, subdir) -> PathBuf`, keeping `guest()`'s signature.
- Test helper: `fn permissions_from_manifest(path: &Path) -> Permissions`, which reads `v2.json` `Permissions` (`UITab`, `StoragePluginDir`, `SimDcsRead`, `NetHttp.Hosts`).

- [ ] **Step 1: Write the tests** in `samples.rs`. The sink collects `post_to_all_pages` messages and replies, waiting with timeouts as `storage.rs`'s `Sink` does.
  - `samples_validate`: for `moving_map`, `fuel_ladder` and `flight_log`, `validate_component(engine, bytes, &permissions_from_manifest(<sample>/v2.json))` is `Ok`. With `storage_plugin_dir: false` it is `Err` (each sample imports `wasi:filesystem`; `SimDcsRead` gates an export, not an import, so it can't be checked this way).
  - `moving_map_posts_state`: start it with a temp `data_dir`, send `dcs_event("SelfData", <fixture>)`, and expect a posted message whose JSON `ownShip.x == 100.5` within 5 s.
  - `fuel_ladder_round_trip`: send `FuelState` and `Route`, then `page_message` `{"type":"get"}`, and the reply JSON has `type == "status"`.
  - `flight_log_writes_on_stop`: send `SimulationStart` and `MissionTime` and `stop()` the handle, then `<data_dir>/sorties.jsonl` has exactly one line, which parses as JSON with a `start_s` field.
- [ ] **Step 2: Run** `cargo nextest run -p okb-plugin-host --test samples` in `rust/`. Expect PASS (the samples exist). If a test fails, fix the sample, not the test.
- [ ] **Step 3: CI:** in the `rust` job, after `cargo fmt --check`, add the steps `cargo fmt --check --manifest-path ../plugins/Cargo.toml`, `cargo test --manifest-path ../plugins/Cargo.toml`, `../plugins/package.ps1`, and a check that `../plugins/rust-toolchain.toml` matches `rust-toolchain.toml` (`if ((Get-FileHash rust-toolchain.toml).Hash -ne (Get-FileHash ../plugins/rust-toolchain.toml).Hash) { throw "plugins/rust-toolchain.toml differs from rust/rust-toolchain.toml" }`). Then add `actions/upload-artifact@v7` with `name: sample-plugins`, `path: plugins/target/plugins/*.OpenKneeboardPlugin` and `if-no-files-found: error`. The installer is not touched.
- [ ] **Step 4: Run** all Rust and samples gates. Expect PASS.
- [ ] **Step 5: Commit** the listed files: `test(samples): host-level sample tests; build sample plugins in CI`.

### Task 9: Plugin author docs and the manual checklist

**Files:**
- Create: `docs/api/web-dashboards/plugins-v2.md`
- Modify: `docs/api/web-dashboards/plugins.md` (a short "Back ends (v2)" note near the top that links to the new page), `docs/internals/plugin-host.md` (a "Phase 3c manual checklist" section), `plugins/common/src/fuel.rs` (table entries from the recorded results)

- [ ] **Step 1: Write `plugins-v2.md`** (front matter `parent: Web Dashboards`, with the same experimental banner as `plugins.md`). Sections:
  - Overview: what a back end is and when it runs (the lifecycle summary from `plugin-host.md`).
  - The `v2.json` fields: `Component` and `Permissions`, a full example, and how it coexists with `v1.json` and `OKBMinimumVersion`.
  - Permissions in plain words, with the install and update dialog behavior.
  - The WIT contract: include `rust/crates/okb-plugin-host/wit/plugin.wit` verbatim, and explain each export and import.
  - Limits: copy every `pub const` in `rust/crates/okb-plugin-host/src/limits.rs` with its value and its meaning.
  - Failure handling and tab states.
  - The JS bridge: `SendToPluginBackend`, the events, the rejection strings and the `{"reply": ...}` note.
  - DCS events: the forwarded list, each payload's shape (from `plugin-host.md` "Forwarded DCS events" and the Task 4 fixtures), and the export-restriction caveat.
  - Units: `GetUnits()` and `unitsChanged`, back ends in SI, and how a plugin may override the setting in its own settings.
  - Building a component in Rust: target, wit-bindgen version, the `cfg(target_family = "wasm")` glue pattern, and `crate-type`.
  - Packaging: the zip layout, and `plugins/package.ps1` as a reference.
  - A `net.http` example: a short Rust snippet using `wasi:http` through the `NetHttp.Hosts` allow-list, as in `rust/test-guests/full`.
  - The samples: what each one shows, where to get them (CI artifact `sample-plugins`), and their source paths.
- [ ] **Step 2: Write the "Phase 3c manual checklist"** in `plugin-host.md`:
  - Install each sample: the dialog lists exactly the three permissions.
  - Run a single-player mission with all three tabs. The map follows own ship and shows the route; the ladder shows status and keeps its plan through a tab switch; the log lists the sortie after the mission ends and after an app exit mid-mission.
  - Change units mid-mission, and all three pages update with no reload.
  - On a multiplayer server with export restrictions, the pages show their "waiting" states.
  - Record `FuelState` raw values against the cockpit gauge for at least two modules, and note the aircraft name and units.
- [ ] **Step 3: Fill in `FUEL_UNITS`** in `fuel.rs` from the recorded results (with the aircraft name exactly as `Aircraft` reports it), add one test per entry in `to_kg`, and list the table in `plugins-v2.md`. **This needs the user in DCS.** If no recording is available when this task runs, leave the table empty, mark this step blocked in the task report and continue. Everything else works with an empty table, which shows "units unknown".
- [ ] **Step 4: Check the docs:** every link resolves (`grep -o '](.*\.md)'` and check that each target exists), and the limits table matches `limits.rs` value for value.
- [ ] **Step 5: Commit** the listed files: `docs(plugins): v2 plugin author guide and Phase 3c checklist`.

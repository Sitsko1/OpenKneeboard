# Phase 3a: Plugin host core, manifest v2 and install permissions — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A tested WebAssembly plugin host (wasmtime, x64, in its own DLL) that validates, sandboxes, limits and stops plugin components, plus `v2.json` parsing, stored approvals, and an install dialog that shows permissions.

**Architecture:** `okb-plugin-host` (Rust rlib) owns the engine, the WIT contract, validation, limits, per-plugin worker threads and the capability implementations. `okb-plugin-ffi` (Rust cdylib, x64 only) exposes a C ABI over it and ships as `OpenKneeboard-PluginHost.dll`, loaded only by the app. The C++ side gains `v2.json` fields, an approval record in `AppSettings`, and a permission-aware install flow. Mission lifecycle, the CEF bridge, DCS data forwarding and hook events, tab states (including "approval needed" for registry plugins) are Phase 3b; samples and contract docs are 3c.

**Tech Stack:** Rust 1.99.1, wasmtime + wasmtime-wasi + wasmtime-wasi-http (one pinned version), wit-bindgen for test guests, target `wasm32-wasip2`, Corrosion v0.6.1, cbindgen 0.29.4, C++/WinUI 3, nlohmann JSON, GoogleTest.

**Spec:** `docs/superpowers/specs/2026-12-16-phase3-plugin-host-design.md` (parent: `docs/superpowers/specs/2026-11-22-rust-port-plugins-passthrough-design.md`).

## Global Constraints

- wasmtime and any plugin-host code are never linked into `okb-ffi`, `OpenKneeboard-SHM`, or any injectable/in-game DLL. Only the app loads `OpenKneeboard-PluginHost.dll`.
- `okb-plugin-host` and `okb-plugin-ffi` are x64 only. Every i686 cargo command excludes them (`--exclude okb-plugin-host --exclude okb-plugin-ffi`); the 32-bit CMake build does not import them.
- WIT package: `openkneeboard:plugin@1.0.0`. Exports `start`, `stop`, `on-page-message(page, message) -> result<string, string>`, `on-dcs-event(name, payload)`, `on-timer`. Imports: `ui` (`post-to-page`, `post-to-all-pages`, `pages`) only with `ui.tab`; `wasi:filesystem` with one preopen `/data` only with `storage.plugin-dir`; `wasi:http/outgoing-handler` only with `net.http`; always: `host` (`log`, `set-timer-interval`, `now-ms`), `wasi:clocks`, `wasi:random`. No `wasi:sockets`, env vars, args, or stdin. `page-id` is a `u64`.
- Manifest permission names (JSON): `"UITab": true`, `"StoragePluginDir": true`, `"NetHttp": { "Hosts": [string] }`, `"SimDcsRead": true`; component: `"Component": { "Path": string }`.
- Limits (one module, `okb-plugin-host/src/limits.rs`): memory 64 MiB per plugin; epoch tick 10 ms; 100 ms of plugin code per call (host I/O time excluded); queue 256 events; timer minimum 100 ms, default off; HTTP 10 s timeout, 8 MiB response cap.
- Queue overflow: drop the oldest `SelfData`, `MissionTime` and timer events first; a page request that cannot be queued is rejected with `"busy"`, never dropped silently.
- HTTP: HTTPS to exact listed hosts only; plain HTTP only to `localhost` or `127.0.0.1` if listed; no redirect to an unlisted host.
- A trap of any kind stops only that plugin; pending page requests reject with `"plugin stopped"`. No automatic restart.
- Messages and payloads crossing the WIT boundary are JSON text.
- Settings JSON stays backward compatible: every new field is optional and old files load unchanged.
- `v1.json` plugins and their install/update dialogs behave exactly as today.
- `unsafe` only in `okb-plugin-ffi`'s FFI module, each block with `// SAFETY:`; the workspace `unsafe_code = "deny"` lint stays on elsewhere.
- US English in docs, comments and UI strings. Commits end with the session's `Co-Authored-By` and `Claude-Session` lines.

## Review Focus

1. A component that imports an interface its manifest did not declare (or one outside the contract) must be refused at validation, never instantiated — Task 2 test `validation_refuses_undeclared_http`, `validation_refuses_unknown_interface`.
2. One plugin spinning, growing memory or panicking must not delay or stop another plugin — Task 4 test `hung_plugin_does_not_delay_other`.
3. A plugin blocked in a slow but legitimate HTTP call must not be killed by the CPU budget — Task 5b test `slow_http_not_counted_against_budget`.
4. `..`, absolute paths and symlink-style escapes from `/data` must fail — Task 5a test `storage_escape_refused`.
5. Existing `v1.json` plugins and existing settings files must load byte-for-byte compatible — Task 7 test `ParsesFullV1` (existing) stays green and Task 8 test `OldSettingsLoadWithoutApprovals`.

---

### Task 1: `okb-plugin-host` crate, WIT contract, test guests

**Files:**
- Create: `rust/crates/okb-plugin-host/Cargo.toml`, `src/lib.rs`, `src/limits.rs`, `wit/plugin.wit`
- Create: `rust/test-guests/Cargo.toml` (its own workspace, not a member of `rust/Cargo.toml`), `rust/test-guests/minimal/` (wit-bindgen guest)
- Create: `rust/crates/okb-plugin-host/tests/common/mod.rs` (guest builder)
- Create: `rust/crates/okb-plugin-host/tests/instantiate.rs`
- Modify: `rust/rust-toolchain.toml` (add `wasm32-wasip2` to `targets`)
- Modify: `.github/workflows/ci.yml:86-87` (i686 build/test exclude the two plugin crates)

**Interfaces:**
- Produces: `okb_plugin_host::limits::{MEMORY_LIMIT_BYTES, EPOCH_TICK, CALL_BUDGET, QUEUE_CAPACITY, MIN_TIMER_INTERVAL, HTTP_TIMEOUT, HTTP_MAX_RESPONSE_BYTES}` (`usize`/`Duration`), `okb_plugin_host::Permissions { ui_tab: bool, storage_plugin_dir: bool, net_http_hosts: Option<Vec<String>>, sim_dcs_read: bool }` (`Clone, Debug, Default, PartialEq`), `okb_plugin_host::new_engine() -> wasmtime::Result<wasmtime::Engine>` (epoch interruption on, component model on).
- Produces (tests): `common::guest(name: &str) -> std::path::PathBuf` — builds `rust/test-guests` once per test process (`OnceLock`) with `cargo build --release --target wasm32-wasip2 --manifest-path <repo>/rust/test-guests/Cargo.toml --target-dir <CARGO_TARGET_TMPDIR>/test-guests`, returns `<target-dir>/wasm32-wasip2/release/<name>.wasm`.
- Guest `minimal` behavior: on `on-page-message(page, msg)` dispatches on `msg`: `"echo:<x>"` → `Ok("<x>")`; `"spin"` → infinite loop; `"alloc"` → allocates 1 MiB blocks in a loop and keeps them (under the host, the failed memory grow traps before it returns); `"panic"` → `panic!`; `"timer:<ms>"` → `set-timer-interval(ms)`, `Ok("")`; `"post:<x>"` → `post-to-all-pages(x)`, `Ok("")`; `"sleep-host"` reserved for Task 5b. It counts `on-timer` calls and `on-dcs-event` calls; `"count"` returns `{"timer":n,"dcs":m}`. `start`/`stop` log `"start"`/`"stop"` via `host.log`.

**Assumptions to verify first (stop and report if false):** the pinned wasmtime release offers the synchronous component linker for `wasmtime-wasi` p2 and `wasmtime-wasi-http` (`add_to_linker_sync` or the current equivalent). Pin the newest non-prerelease wasmtime; record the version in `Cargo.toml` comments.

- [ ] **Step 1: Write `wit/plugin.wit`** with the package, interfaces and world exactly as in Global Constraints. Two worlds: `plugin` (the full contract a guest targets) — the guest crate uses only what it imports.
- [ ] **Step 2: Write the failing test** `tests/instantiate.rs::minimal_guest_starts_and_echoes`: build `minimal`, instantiate it with `Permissions { ui_tab: true, ..Default::default() }` through a test-only helper `okb_plugin_host::testing::instantiate(engine, wasm, perms, sink) -> Instance`, call `start`, then `on-page-message(1, "echo:hi")` returns `Ok("hi")`, and the captured log contains `"start"`.
- [ ] **Step 3: Run** `cargo nextest run -p okb-plugin-host` — Expected: FAIL (crate/helper missing).
- [ ] **Step 4: Implement** the crate: `wasmtime::component::bindgen!` host bindings from `wit/plugin.wit`, `new_engine`, `Permissions`, `limits.rs` with the Global Constraints values, a `testing` module (behind `#[cfg(any(test, feature = "testing"))]`, enabled for its own integration tests via a dev-dependency self-feature) that links always-on imports plus `ui` when permitted.
- [ ] **Step 5: Run** `cargo nextest run -p okb-plugin-host` — Expected: PASS. Run `cargo clippy -p okb-plugin-host --all-targets -- -D warnings` and `cargo fmt --check` — clean. Run `cargo build --workspace --target i686-pc-windows-msvc --exclude okb-plugin-host --exclude okb-plugin-ffi` — succeeds.
- [ ] **Step 6: Commit** `feat(okb-plugin-host): crate, WIT contract plugin@1.0.0, test guests`.

### Task 2: Install-time validation

**Files:**
- Create: `rust/crates/okb-plugin-host/src/validate.rs`
- Create: `rust/test-guests/full/` (guest that also imports `wasi:filesystem` and `wasi:http/outgoing-handler`)
- Create: `rust/crates/okb-plugin-host/tests/data/unknown-import.wat` (component text importing `example:other/thing`)
- Test: `rust/crates/okb-plugin-host/tests/validate.rs`

**Interfaces:**
- Consumes: `Permissions`, `new_engine` (Task 1).
- Produces: `okb_plugin_host::validate_component(engine: &Engine, wasm: &[u8], perms: &Permissions) -> Result<(), ValidationError>`; `ValidationError` enum (`thiserror` or hand `Display`): `NotAComponent(String)`, `UndeclaredImport { interface: String, permission: &'static str }`, `UnknownImport(String)`, `MissingExport(String)`. `permission` uses the manifest names (`"UITab"`, `"StoragePluginDir"`, `"NetHttp"`).
- Guest `full`: same message dispatch as `minimal`, plus `"write:<name>:<text>"`, `"read:<name>"`, `"escape"` (tries `../outside.txt`, `/outside.txt`, `C:\\outside.txt`; returns which, if any, succeeded), `"fetch:<url>"` (returns status and body length, or the error string).

- [ ] **Step 1: Write failing tests:**
  - `validation_accepts_minimal_with_ui_tab` — `minimal` + `UITab` → `Ok`.
  - `validation_refuses_ui_without_ui_tab` — `minimal` + no permissions → `UndeclaredImport { permission: "UITab", .. }`.
  - `validation_refuses_undeclared_http` — `full` + `UITab` + `StoragePluginDir` → `UndeclaredImport { permission: "NetHttp", .. }`.
  - `validation_refuses_undeclared_storage` — `full` + `UITab` + `NetHttp{hosts:["localhost"]}` → `permission: "StoragePluginDir"`.
  - `validation_accepts_full_with_all` → `Ok`.
  - `validation_refuses_unknown_interface` — `unknown-import.wat` → `UnknownImport("example:other/thing")`.
  - `validation_refuses_core_module` — a core wasm module → `NotAComponent`.
- [ ] **Step 2: Run** — Expected: FAIL.
- [ ] **Step 3: Implement** by reading the component's import names from `Component::component_type(engine).imports(engine)` and mapping each to the permission that gates it (`wasi:filesystem/*` → `StoragePluginDir`, `wasi:http/*` → `NetHttp`, the `ui` interface → `UITab`, always-on set → none; `wasi:io`, `wasi:clocks`, `wasi:random`, `wasi:cli/{stdout,stderr,exit,environment}` minimal set as wasip2 guests require, with environment returning empty), anything else → `UnknownImport`. Check required exports exist.
- [ ] **Step 4: Run** — PASS; clippy, fmt clean.
- [ ] **Step 5: Commit** `feat(okb-plugin-host): refuse components whose imports exceed their permissions`.

### Task 3: Memory cap and CPU budget

**Files:**
- Create: `rust/crates/okb-plugin-host/src/instance.rs` (store data, limiter, epoch deadline handling, call wrappers)
- Test: `rust/crates/okb-plugin-host/tests/limits.rs`

**Interfaces:**
- Consumes: Task 1 bindings and `limits`.
- Produces: `okb_plugin_host::StopReason` enum: `Requested`, `MissionEnded` (reserved for 3b), `OutOfMemory`, `CpuBudget`, `Trap(String)`; `Display` gives the user-facing text ("ran out of memory", "took too long", "crashed: <msg>"). `instance::PluginInstance::call_*` methods return `Result<T, StopReason>`; after any `Err` the instance is unusable.
- An epoch ticker: `okb_plugin_host::EpochTicker::start(engine: Engine) -> EpochTicker` (thread incrementing the epoch every `EPOCH_TICK`, stopped on drop).

- [ ] **Step 1: Write failing tests** (each with a 5 s test timeout guard):
  - `memory_bomb_stops_with_out_of_memory` — `minimal` `"alloc"` → `Err(StopReason::OutOfMemory)`.
  - `spin_stops_with_cpu_budget` — `minimal` `"spin"` → `Err(StopReason::CpuBudget)` within 1 s wall time.
  - `panic_stops_with_trap` — `"panic"` → `Err(StopReason::Trap(_))`.
  - `instance_unusable_after_stop` — after a trap, a further call returns the same `Err` without entering the guest.
  - `budget_resets_per_call` — 20 consecutive `"echo:x"` calls with a 15 ms host sleep between them all succeed.
- [ ] **Step 2: Run** — FAIL.
- [ ] **Step 3: Implement:** `StoreLimitsBuilder::memory_size(MEMORY_LIMIT_BYTES).trap_on_grow_failure(true)`; before each guest call set the epoch deadline to `CALL_BUDGET / EPOCH_TICK` ticks; map wasmtime trap codes (`Trap::Interrupt` → `CpuBudget`, grow failure → `OutOfMemory`, else `Trap`).
- [ ] **Step 4: Run** — PASS; clippy, fmt clean.
- [ ] **Step 5: Commit** `feat(okb-plugin-host): per-plugin memory cap and CPU budget`.

### Task 4: Worker threads, event queue, timer and host imports

**Files:**
- Create: `rust/crates/okb-plugin-host/src/host.rs`, `src/queue.rs`
- Test: `rust/crates/okb-plugin-host/tests/host.rs`, unit tests in `src/queue.rs`

**Interfaces:**
- Consumes: Tasks 1–3.
- Produces:
  - `pub trait PluginSink: Send + Sync { fn post_to_page(&self, page: u64, message: String); fn post_to_all_pages(&self, message: String); fn page_reply(&self, request: u64, result: Result<String, String>); fn stopped(&self, reason: &StopReason); fn log(&self, level: LogLevel, message: &str); }`
  - `pub enum LogLevel { Debug, Info, Warn, Error }`
  - `pub struct PluginSpec { pub id: String, pub wasm_path: PathBuf, pub data_dir: PathBuf, pub permissions: Permissions }`
  - `pub struct Host` — `Host::new() -> wasmtime::Result<Host>` (engine + epoch ticker); `Host::start(&self, spec: PluginSpec, sink: Arc<dyn PluginSink>) -> Result<PluginHandle, StartError>` (validates, spawns the worker, calls `start`).
  - `pub struct PluginHandle` — `page_message(&self, page: u64, request: u64, message: String)` (on full queue calls `sink.page_reply(request, Err("busy"))`), `dcs_event(&self, name: String, payload: String)`, `set_pages(&self, pages: Vec<u64>)`, `stop(self)` (enqueues `stop`, joins the worker with a timeout of `CALL_BUDGET` × 2 + 1 s, then drops). Drop without `stop` behaves like `stop`.
  - `pub enum StartError { Io(std::io::Error), Validation(ValidationError), Instantiate(String), Start(StopReason) }`
- `dcs_event` is dropped (not queued) unless `permissions.sim_dcs_read`; test `dcs_events_need_permission` (`minimal` without `SimDcsRead`, 5 events, `count.dcs == 0`).
- Queue rules from Global Constraints. When a plugin stops for any reason: every queued page request gets `page_reply(request, Err("plugin stopped"))`, then `sink.stopped(&reason)` exactly once.

- [ ] **Step 1: Write failing tests:**
  - queue unit tests: `overflow_drops_oldest_superseded_first` (256 mixed events, push `SelfData` → oldest `SelfData` dropped), `overflow_rejects_page_request_as_busy` (queue full of non-droppable page requests → new request returned as rejected), `order_preserved`.
  - `events_delivered_in_order` — 50 `dcs_event`s then `"count"` → `dcs: 50`.
  - `hung_plugin_does_not_delay_other` — plugin A `"spin"`, plugin B `"echo:x"` replies within 50 ms; A later reports `CpuBudget` via `stopped`.
  - `pending_requests_rejected_on_stop` — A `"spin"` followed by 3 `"echo"` requests → those 3 replies are `Err("plugin stopped")`; `stopped` called once.
  - `timer_respects_minimum` — `"timer:10"` → over 1 s, `count.timer` between 8 and 11 (clamped to 100 ms).
  - `post_reaches_sink` — `"post:hello"` → `sink.post_to_all_pages("hello")`.
  - `stop_calls_guest_stop` — log contains `"stop"`; `stopped(Requested)`.
- [ ] **Step 2: Run** — FAIL.
- [ ] **Step 3: Implement** one `std::thread` per plugin owning its `Store`; a `Mutex<VecDeque>` + `Condvar` queue (or `std::sync::mpsc` plus the overflow logic in `queue.rs`); the timer is a deadline the worker waits on. `ui.pages()` returns the last `set_pages` list.
- [ ] **Step 4: Run** — PASS; clippy, fmt clean.
- [ ] **Step 5: Commit** `feat(okb-plugin-host): per-plugin worker threads, bounded queue, timer`.

### Task 5a: `storage.plugin-dir`

**Files:**
- Modify: `rust/crates/okb-plugin-host/src/instance.rs` (WASI context)
- Test: `rust/crates/okb-plugin-host/tests/storage.rs`

**Interfaces:**
- Consumes: Task 4 `Host`, guest `full`.
- Produces: with `storage_plugin_dir`, `spec.data_dir` (created if missing) preopened read-write as `/data`; without it, no preopen.

- [ ] **Step 1: Write failing tests:**
  - `storage_round_trip` — `"write:a.txt:hello"`, then a new instance of the same plugin `"read:a.txt"` → `"hello"`; the file exists at `data_dir/a.txt`.
  - `storage_escape_refused` — `"escape"` → reports none succeeded; no `outside.txt` created next to `data_dir` or at the drive root.
  - `data_dir_created` — a missing `data_dir` is created at start.
- [ ] **Step 2: Run** — FAIL.
- [ ] **Step 3: Implement** with `WasiCtxBuilder::preopened_dir(data_dir, "/data", DirPerms::all(), FilePerms::all())` (current names per pinned version); no env, args or stdin; stdout and stderr go to `sink.log` at `Info`/`Warn`.
- [ ] **Step 4: Run** — PASS; clippy, fmt clean.
- [ ] **Step 5: Commit** `feat(okb-plugin-host): storage.plugin-dir as a /data preopen`.

### Task 5b: `net.http` with an allow-list

**Files:**
- Create: `rust/crates/okb-plugin-host/src/http.rs`
- Test: `rust/crates/okb-plugin-host/tests/http.rs` (a `std::net::TcpListener` HTTP/1.1 test server on `127.0.0.1:0`)

**Interfaces:**
- Consumes: Task 4, guest `full`.
- Produces: `http::is_allowed(url: &http::Uri, hosts: &[String]) -> bool` (pure; unit-tested); the outgoing-request hook rejects anything not allowed with `ErrorCode::HttpRequestDenied`; per-request timeout `HTTP_TIMEOUT`; responses over `HTTP_MAX_RESPONSE_BYTES` fail; redirects are not followed by the host (the guest sees the 3xx).

- [ ] **Step 1: Write failing tests:**
  - unit: `allows_https_listed`, `refuses_https_unlisted`, `refuses_http_non_localhost` (even if listed), `allows_http_localhost_listed`, `refuses_http_localhost_unlisted`, `host_match_is_exact` (`evil.example.com` ≠ `example.com`; `example.com.evil.net` refused).
  - `fetch_localhost_allowed` — server returns 200 with 10 bytes → guest gets status 200, length 10.
  - `fetch_unlisted_refused` — host list `["localhost"]`, URL `http://127.0.0.1:<port>/` → refused (exact match).
  - `response_cap_enforced` — server streams 9 MiB → guest gets an error.
  - `slow_http_not_counted_against_budget` — server delays 500 ms → guest gets 200; plugin not stopped.
- [ ] **Step 2: Run** — FAIL.
- [ ] **Step 3: Implement** the hook in the `WasiHttpView` impl (`send_request` or the pinned equivalent). For the CPU budget, extend the epoch deadline around host calls (for example `epoch_deadline_callback` that grants another budget while the store is inside a host call); keep this in `instance.rs`.
- [ ] **Step 4: Run** — PASS; clippy, fmt clean.
- [ ] **Step 5: Commit** `feat(okb-plugin-host): net.http with exact-host allow-list and limits`.

### Task 6: `okb-plugin-ffi` DLL and CMake packaging

**Files:**
- Create: `rust/crates/okb-plugin-ffi/Cargo.toml` (`crate-type = ["cdylib"]`), `src/lib.rs`, `cbindgen.toml`, `include/okb_plugin_ffi.h` (generated, committed)
- Modify: `third-party/corrosion.cmake` (import `okb-plugin-ffi` only when `NOT BUILD_IS_32BIT`)
- Modify: `src/app/app-common/CMakeLists.txt` (link the import library, copy the DLL to `${BUILD_OUT_BINDIR}/OpenKneeboard-PluginHost.dll` with its PDB, add to `runtime-dependencies`)
- Create: `src/tests/PluginHostFFI_test.cpp`; Modify: `src/tests/CMakeLists.txt`
- Modify: `.github/workflows/ci.yml` (nextest x64 includes the new crates)

**Interfaces:**
- Consumes: Task 4 `Host`, `PluginHandle`, `PluginSink`, `StopReason`; Task 2 `validate_component`.
- Produces (C ABI, all `extern "C"`, `okb_plugin_` prefix, UTF-8 `const char*` + length pairs, never panics across the boundary — each entry point wrapped in `catch_unwind` returning an error code):
  - `okb_plugin_host* okb_plugin_host_create(void)`, `void okb_plugin_host_destroy(okb_plugin_host*)`
  - `int32_t okb_plugin_validate(const uint8_t* wasm, size_t len, const char* permissions_json, size_t pj_len, okb_plugin_string* error_out)` — 0 ok; non-zero with a message in `error_out`.
  - `okb_plugin* okb_plugin_start(okb_plugin_host*, const okb_plugin_spec*, const okb_plugin_callbacks*, okb_plugin_string* error_out)` — `okb_plugin_spec { id, wasm_path, data_dir, permissions_json }`; `okb_plugin_callbacks { void* context; post_to_page(ctx, u64 page, const char*, size_t); post_to_all_pages(ctx, const char*, size_t); page_reply(ctx, u64 request, bool ok, const char*, size_t); stopped(ctx, int32_t reason, const char*, size_t); log(ctx, int32_t level, const char*, size_t); }`. Callbacks run on the plugin's worker thread; the C++ side must post to its dispatcher.
  - `void okb_plugin_page_message(okb_plugin*, uint64_t page, uint64_t request, const char*, size_t)`, `void okb_plugin_dcs_event(okb_plugin*, const char* name, size_t, const char* payload, size_t)`, `void okb_plugin_set_pages(okb_plugin*, const uint64_t*, size_t)`, `void okb_plugin_stop(okb_plugin*)` (consumes the handle).
  - `void okb_plugin_string_free(okb_plugin_string*)`; `okb_plugin_string { char* data; size_t len; }`.
  - `permissions_json` uses the manifest's `Permissions` object shape (Global Constraints), parsed with `serde_json` in Rust.

- [ ] **Step 1: Write failing tests:** Rust unit tests for `permissions_json` parsing (`{}` → default; `{"NetHttp":{"Hosts":["a"]}}` → hosts; malformed → error code). C++ `PluginHostFFI_test.cpp`: `ValidateRejectsGarbage` (random bytes → non-zero, non-empty message); `StartEchoStop` using the `minimal` guest path passed in by CMake (`OKB_TEST_GUEST_MINIMAL`, built by a CMake custom command running the same cargo command as Task 1's helper) — send `"echo:hi"`, wait up to 2 s for `page_reply(ok, "hi")`, stop, `stopped(Requested)`.
- [ ] **Step 2: Run** `cargo nextest run -p okb-plugin-ffi` and `ctest -R PluginHostFFI` — FAIL.
- [ ] **Step 3: Implement** the crate (allow `unsafe_code` only in its FFI module with `// SAFETY:` on each block), cbindgen header, CMake wiring. Confirm the 32-bit CMake configure still succeeds and does not reference the new targets.
- [ ] **Step 4: Run** both — PASS. Full gates: nextest x64 workspace; nextest i686 with the two excludes; clippy `-D warnings` both; fmt; CMake build (x64) including `OpenKneeboardApp.exe`; `ctest`. Check with `dumpbin /dependents` that `OpenKneeboard-OpenXR-Rust64.dll` and the C++ layer DLLs do not depend on `OpenKneeboard-PluginHost.dll` and that no in-game DLL grew by more than 100 KB.
- [ ] **Step 5: Commit** `feat(okb-plugin-ffi): C ABI DLL for the plugin host, app-only`.

### Task 7: `v2.json` in the C++ manifest

**Files:**
- Modify: `src/app/app-common/include/OpenKneeboard/Plugin.hpp`, `src/app/app-common/Plugin.cpp`
- Modify: `src/app/app-common/PluginStore.cpp` (`LoadPluginsFromFilesystem`: prefer `v2.json`, else `v1.json`; registry paths may name either)
- Create: `src/tests/data/plugin-v2-full.json`, `plugin-v2-no-component.json`
- Modify: `src/tests/PluginManifest_test.cpp`

**Interfaces:**
- Produces:
  - `struct Plugin::Component { std::string mPath; }`
  - `struct Plugin::Permissions { bool mUITab {false}; bool mStoragePluginDir {false}; std::optional<NetHttp> mNetHttp; bool mSimDcsRead {false}; struct NetHttp { std::vector<std::string> mHosts; }; }` with `operator==`
  - `Plugin` gains `std::optional<Component> mComponent; Permissions mPermissions;` — JSON keys `Component`, `Permissions` (sparse; absent in v1 files).
  - `nlohmann::json ToHostPermissionsJSON(const Plugin::Permissions&)` — the exact object the FFI expects.
  - `bool Plugin::HasComponent() const noexcept`

- [ ] **Step 1: Write failing tests:** `ParsesFullV2` (component path, all four permissions, two hosts); `V2WithoutComponentIsLikeV1` (`HasComponent()` false, permissions default); `V2RoundTrips` (to_json → from_json equal); `PermissionsJSONMatchesManifestShape`; existing `ParsesFullV1` and minimal tests unchanged and green.
- [ ] **Step 2: Run** `ctest -R PluginManifest` — FAIL.
- [ ] **Step 3: Implement** with `OPENKNEEBOARD_DEFINE_SPARSE_JSON` like the existing structs; `PluginStore` change is a filename preference only.
- [ ] **Step 4: Run** — PASS; full `ctest` green.
- [ ] **Step 5: Commit** `feat(app): parse v2.json component and permissions`.

### Task 8: Stored approvals

**Files:**
- Modify: `src/app/app-common/include/OpenKneeboard/AppSettings.hpp`, `src/app/app-common/AppSettings.cpp`
- Create: `src/app/app-common/include/OpenKneeboard/PluginApproval.hpp`, `src/app/app-common/PluginApproval.cpp`
- Create: `src/tests/PluginApproval_test.cpp`; Modify: `src/tests/CMakeLists.txt`

**Interfaces:**
- Consumes: Task 7 `Plugin::Permissions`.
- Produces:
  - `AppSettings::mPluginApprovals` : `std::map<std::string /*plugin ID*/, Plugin::Permissions>` (sparse, optional key `PluginApprovals`).
  - `bool IsCoveredBy(const Plugin::Permissions& declared, const Plugin::Permissions& approved) noexcept` — every declared flag is approved, and every declared host is in the approved host list.
  - `Plugin::Permissions NewPermissions(const Plugin::Permissions& declared, const Plugin::Permissions& approved)` — only what is declared but not approved (for the update dialog).

- [ ] **Step 1: Write failing tests:** `EmptyDeclaredAlwaysCovered`; `FlagNotApprovedNotCovered`; `ExtraHostNotCovered`; `SubsetCovered`; `NewPermissionsListsOnlyAdditions` (approved `{UITab, hosts:[a]}`, declared `{UITab, SimDcsRead, hosts:[a,b]}` → `{SimDcsRead, hosts:[b]}`); `OldSettingsLoadWithoutApprovals` (an `AppSettings` JSON without `PluginApprovals` loads with an empty map and round-trips without adding the key when empty).
- [ ] **Step 2: Run** — FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** — PASS.
- [ ] **Step 5: Commit** `feat(app): store plugin permission approvals`.

### Task 9: Permission-aware install and update

**Files:**
- Modify: `src/app/app-winui3/InstallPlugin.cpp`
- Modify: `docs/internals/` — add a short "Phase 3a manual checks" section to a new `docs/internals/plugin-host.md`

**Interfaces:**
- Consumes: Task 6 `okb_plugin_validate`, Task 7 `Plugin` v2 fields, Task 8 approvals and helpers.

Behavior:
- Read `v2.json` from the zip if present, else `v1.json`.
- If `HasComponent()`: read the component bytes from the zip at `mComponent->mPath` (refuse paths that escape the zip root), call `okb_plugin_validate` with `ToHostPermissionsJSON`; on failure show the existing error dialog with the message and stop.
- Install dialog (component plugins): title "Install Plugin?"; body names the plugin and author, then "This plugin will be able to:" and one line per permission: `UITab` "Exchange messages with its own kneeboard pages", `StoragePluginDir` "Store its own files on this computer", `NetHttp` "Connect to: <host>, <host>", `SimDcsRead` "Read your aircraft, position, fuel, route and messages from DCS". Buttons Install / Cancel.
- Update dialog (component plugins): if `NewPermissions` is empty, the existing update dialog; otherwise the existing text plus "This update also asks to:" and the new lines.
- On confirm, after extraction succeeds, store the declared permissions in `mPluginApprovals[plugin.mID]` and save settings.
- `v1.json` and v2-without-component: exactly today's dialogs; no approval stored.

- [ ] **Step 1: Write** `docs/internals/plugin-host.md` "Phase 3a manual checks": install a v2 test plugin built from `rust/test-guests/full` (package script or manual zip, documented) and see every permission line; cancel leaves nothing installed and no approval; install stores the approval; an update adding `SimDcsRead` shows only that line; a zip whose component imports undeclared `NetHttp` shows the error and installs nothing; a v1 plugin installs with the old dialog.
- [ ] **Step 2: Implement** the flow; keep strings in `_()` like the existing code.
- [ ] **Step 3: Build** `OpenKneeboardApp.exe` (x64) — succeeds; full `ctest` green.
- [ ] **Step 4: Commit** `feat(app): permission-aware install and update for v2 plugins`.

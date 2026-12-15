# Phase 2c: Heartbeat Watchdog (R3) and Frame-Time Budget (R4) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The Rust OpenXR layer hides the kneeboard while the app's heartbeat is more than 2 s stale and shows it again when the heartbeat resumes. The app stamps the heartbeat on every frame-timer tick. The layer times its own `xrEndFrame` work and logs and flags a sustained overrun.

**Architecture:** `okb-shm` gains a heartbeat-only write and a raw heartbeat read, exposed through `okb-ffi` to the C++ `SHM::Writer` and called from `MainWindow::FrameTick`. A new `okb-xr-layer/src/isolation.rs` holds the three constants and the pure decision logic (`heartbeat_stale`, `Budget`). `Kneeboard::end_frame` checks the heartbeat before `maybe_get` and times itself with an injectable clock (`now_ns: fn() -> i64`), so unit tests never sleep.

**Tech Stack:** Rust (`rust/crates/okb-shm`, `okb-ffi`, `okb-xr-layer`), cbindgen, C++ (`src/lib/SHM.cpp`, `src/app`), the GoogleTest harness (`src/tests/OpenXRLayerHarness.{hpp,cpp}`, `OpenXRLayerIsolation_test.cpp`), `cargo nextest`, CMake.

**Spec:** `docs/superpowers/specs/2026-12-14-phase2c-watchdog-budget-design.md` (parent: `2026-11-22-rust-port-plugins-passthrough-design.md`, section 4.2).

## Global Constraints

- `STALE_AFTER_NS = 2_000_000_000`, `FRAME_BUDGET_NS = 500_000`, `OVER_BUDGET_FRAMES = 10`, all in `okb-xr-layer/src/isolation.rs` and nowhere else.
- A heartbeat stamp of 0, or one later than now, is never stale.
- Stale means forwarding the game's call unmodified for that frame. It never means `crate::disable`, and nothing is torn down.
- R4 only logs and sets a flag. Nothing reads `over_budget()` for behavior in this phase.
- The layer's measured time ends just before the final call to the runtime's `xrEndFrame`. Only frames that reach `render_layers` count. Early forwards neither count nor reset the run.
- Logging goes through `crate::log`. There is one line when the heartbeat goes stale, one when it resumes, and at most one over-budget line per `Kneeboard`.
- The SHM wire format does not change. The C++ layer does not change.
- Both clocks are `okb_shm::steady_clock_now_ns` (QPC ns).
- 64-bit and 32-bit layer DLLs both get every change. `unsafe` stays in the boundary modules, each block with a `// SAFETY:` comment. The release profile stays `panic = unwind`. US English in docs and comments.
- Gates (from the worktree root unless noted): in `rust/`, run `cargo nextest run --workspace` and `cargo clippy --workspace --all-targets -- -D warnings`, each with `--target x86_64-pc-windows-msvc` and `--target i686-pc-windows-msvc`, plus `cargo fmt --check`. Then `cmake --build build-tests --config RelWithDebInfo --parallel` and `ctest --test-dir build-tests -C RelWithDebInfo`, with `OKB_REQUIRE_D3D11_HARNESS=1 OKB_REQUIRE_D3D12_HARNESS=1 OKB_REQUIRE_VULKAN_HARNESS=1`. Do not run any of them while OpenKneeboard is running.

## Review Focus

- **The app is killed, then restarted with a new SHM session while the layer is stale:** the first frame after resume is the new app's frame, never the old `last_good`. Pinned in Task 3 (`stale_clears_last_good`).
- **The app closes gracefully while stale, then a new app attaches:** the layer forwards while detached, then logs one "resumed" line and draws. Pinned in Task 3 (`detach_while_stale_then_reattach_draws`).
- **A zero or future heartbeat stamp** (an attach racing the first stamp, or a clock oddity): it is not stale, there's no overflow on `now - stamp`, and there's no panic. Pinned in Task 2 (`zero_stamp_is_not_stale`, `future_stamp_is_not_stale`, `extreme_values_do_not_overflow`).
- **Early-forward frames interleaved with slow frames** (the game submits `layer_count == 0` frames, or the app has no layers): they neither count toward nor reset the over-budget run. Pinned in Task 4 (`early_forward_frames_do_not_count`).
- **The app tears down and recreates its renderer** (`KneeboardState.cpp:979` and `:995`) around a frame tick: the tick on a null renderer or an empty writer does nothing. Pinned in Task 5, Step 1.

---

### Task 1: SHM heartbeat API (Rust, FFI, C++ writer)

**Files:**
- Modify: `rust/crates/okb-shm/src/v2/writer.rs`, `rust/crates/okb-shm/src/v2/reader.rs`, `rust/crates/okb-shm/src/lib.rs` (re-export), `rust/crates/okb-shm/src/v2/tests.rs`
- Modify: `rust/crates/okb-ffi/src/lib.rs`, `rust/crates/okb-ffi/src/tests.rs`, `rust/crates/okb-ffi/include/okb_ffi.h` (regenerated)
- Modify: `src/lib/include/OpenKneeboard/SHM.hpp`, `src/lib/SHM.cpp`, `src/lib/SHM/WriterState.hpp`, `src/tests/SHM_test.cpp`

**Interfaces:**
- Produces: `okb_shm::v2::Writer::heartbeat(&self)` stamps `heartbeat_ns` with `steady_clock_now_ns()` (`Release`) and touches nothing else.
- Produces: `okb_shm::v2::Reader::heartbeat_ns(&self) -> i64` (`Acquire` load of the raw stamp).
- Produces: `pub fn okb_shm::steady_clock_now_ns() -> i64`. It's the existing `win32` function, made public and re-exported from the crate root.
- Produces: `void okb_shm_writer_heartbeat(struct OkbShmWriter *writer)`, with the same safety contract as `okb_shm_writer_submit_empty_frame`.
- Produces: C++ `void SHM::Writer::Heartbeat()`. The caller holds the writer's lock, and it transitions `Locked -> Heartbeating -> Locked` through `make_scoped_state_transitions`, as `SubmitEmptyFrame` does.

- [ ] **Step 1: Write the failing tests**
  - `okb-shm` `v2/tests.rs`, `heartbeat_stamps_without_publishing`: attach with one `submit_frame`, record `frame_count()`, `latest` and `heartbeat_ns()`, wait until `steady_clock_now_ns()` has advanced, then call `writer.heartbeat()`. Assert that `heartbeat_ns()` increased and that `frame_count()` and the `latest` slot are unchanged.
  - `okb-ffi` `tests.rs`, `writer_heartbeat_stamps`: through `okb_shm_writer_new`, `okb_shm_writer_submit_frame` and then `okb_shm_writer_heartbeat`, assert that a v2 `Reader` sees `heartbeat_ns()` increase.
  - `SHM_test.cpp`, `TEST(SHM, HeartbeatUnderLock)`: with `std::unique_lock lock(writer)`, call `writer.Heartbeat()` twice. Assert that `GetFrameCountForMetricsOnly()` is unchanged and that there's no state-machine failure.
- [ ] **Step 2: Run** `cargo nextest run -p okb-shm -p okb-ffi` in `rust/`. Expected: FAIL to compile (the methods are missing).
- [ ] **Step 3: Implement** the Rust methods and the FFI function. Regenerate the header with `cbindgen --config cbindgen.toml --output include/okb_ffi.h` in `rust/crates/okb-ffi`. Add `Heartbeating` to `OPENKNEEBOARD_SHM_WRITER_STATES` and its two transitions next to `SubmittingEmptyFrame`'s. Then add `Writer::Heartbeat()`.
- [ ] **Step 4: Run** the Step 2 command, then the Gates. Expected: PASS, with `SHM.HeartbeatUnderLock` passing.
- [ ] **Step 5: Commit:** `feat(okb-shm): a heartbeat-only write, through okb-ffi to SHM::Writer`.

### Task 2: Isolation constants and decision logic

**Files:**
- Create: `rust/crates/okb-xr-layer/src/isolation.rs` (with a `#[cfg(test)] mod tests`)
- Modify: `rust/crates/okb-xr-layer/src/lib.rs` (`mod isolation;`)

**Interfaces:**
- Produces: `pub(crate) const STALE_AFTER_NS: i64`, `FRAME_BUDGET_NS: i64` and `OVER_BUDGET_FRAMES: u32`, with the values from Global Constraints.
- Produces: `pub(crate) fn heartbeat_stale(stamp_ns: i64, now_ns: i64) -> bool`. It returns `false` for `stamp_ns == 0` or `stamp_ns > now_ns`, and otherwise `now_ns - stamp_ns > STALE_AFTER_NS`, with no overflow.
- Produces: `#[derive(Default)] pub(crate) struct Budget` with `pub(crate) fn record(&mut self, layer_ns: i64) -> bool` and `pub(crate) fn over_budget(&self) -> bool`. `record` is called once per worked frame. A frame over `FRAME_BUDGET_NS` extends the run, and a frame at or under it resets the run and clears the flag. When the run reaches `OVER_BUDGET_FRAMES`, the flag is set. `record` returns `true` only the first time the flag is ever set on this `Budget`, which tells the caller to log.

- [ ] **Step 1: Write the failing tests** in `isolation.rs`:
  - `fresh_stamp_is_not_stale`: `heartbeat_stale(1_000, 1_000 + STALE_AFTER_NS)` is `false`.
  - `old_stamp_is_stale`: `heartbeat_stale(1_000, 1_001 + STALE_AFTER_NS)` is `true`.
  - `zero_stamp_is_not_stale`: `heartbeat_stale(0, i64::MAX)` is `false`.
  - `future_stamp_is_not_stale`: `heartbeat_stale(5_000, 4_000)` is `false`.
  - `extreme_values_do_not_overflow`: `heartbeat_stale(i64::MIN, i64::MAX)` and `heartbeat_stale(1, i64::MIN)` don't panic.
  - `over_budget_after_k_frames`: 9 calls to `record(FRAME_BUDGET_NS + 1)` leave `over_budget()` `false` and all return `false`. The 10th returns `true` and sets `over_budget()`.
  - `at_budget_is_not_over`: 20 calls to `record(FRAME_BUDGET_NS)` leave `over_budget()` `false`.
  - `under_budget_frame_resets_run`: 9 over, 1 under, then 9 over leaves `over_budget()` `false`.
  - `flag_clears_on_good_frame`: 10 over, then 1 under, leaves `over_budget()` `false`.
  - `over_budget_logs_once`: 10 over (`true`), 1 under, then 10 over again. The second run sets the flag, and no `record` call in it returns `true`.
- [ ] **Step 2: Run** `cargo nextest run -p okb-xr-layer isolation::` in `rust/`. Expected: FAIL to compile.
- [ ] **Step 3: Implement** the interfaces above.
- [ ] **Step 4: Run** the Step 2 command. Expected: PASS.
- [ ] **Step 5: Commit:** `feat(okb-xr-layer): watchdog and frame-budget constants and decisions`.

### Task 3: Heartbeat watchdog in the layer, with harness fault injection

**Files:**
- Modify: `rust/crates/okb-xr-layer/src/kneeboard.rs` (`Kneeboard`, `end_frame`, `tests`)
- Modify: `rust/crates/okb-xr-layer/src/test_support.rs` (the test clock and log capture), `rust/crates/okb-xr-layer/src/lib.rs` (`log`)
- Modify: `src/tests/OpenXRLayerHarness.hpp` (`HarnessStep`), `src/tests/OpenXRLayerHarness.cpp` (the step loop, about line 1834), `src/tests/OpenXRLayerIsolation_test.cpp`

**Interfaces:**
- Consumes: `Reader::heartbeat_ns`, `okb_shm::steady_clock_now_ns`, `SHM::Writer::Heartbeat` (Task 1), and `isolation::heartbeat_stale` (Task 2).
- Produces: the `Kneeboard` field `pub(crate) now_ns: fn() -> i64`, which `new` sets to `okb_shm::steady_clock_now_ns`. Tests replace it. Task 4 also uses it.
- Produces: the `Kneeboard` field `stale: bool`, which starts `false`.
- Produces in `test_support.rs`: a thread-local `TEST_NOW_NS: Cell<i64>` and `pub(crate) fn test_now() -> i64`. Also a thread-local `LOGGED: RefCell<Vec<String>>`, which `crate::log` appends every message to under `#[cfg(test)]` (in addition to `OutputDebugStringW`), and `pub(crate) fn logged_containing(needle: &str) -> usize`, which counts the matching lines. `setup()` clears both.
- Produces in the `kneeboard.rs` test module: `fn set_heartbeat_age(kneeboard: &mut Kneeboard<Recording>, age_ns: i64)`, which sets `TEST_NOW_NS` to the reader's `heartbeat_ns() + age_ns`. The `kneeboard()` helper sets `now_ns = test_now`.
- Produces: the harness fields `HarnessStep::mFeederSilence` (`std::chrono::milliseconds`, default `0`) and `HarnessStep::mHeartbeatDuringSilence` (`bool`, default `false`). When `mFeederSilence > 0`, the step publishes nothing, and the harness waits `mFeederSilence` before the game's `xrEndFrame`. If `mHeartbeatDuringSilence` is also set, the harness calls `writer.Heartbeat()` under the writer lock every 100 ms during the wait.

- [ ] **Step 1: Write the failing unit tests** in `kneeboard.rs`'s `tests`:
  - `fresh_heartbeat_draws`: submit, set the age to 0, then `end_frame`. Expect it not forwarded unchanged, and `drawn.len() == 1`.
  - `stale_heartbeat_forwards`: submit, set the age to `STALE_AFTER_NS + 1`, then `end_frame`. Expect it forwarded unchanged, `drawn` empty and `!disabled()`.
  - `resumed_heartbeat_draws_again`: run stale, then set the age to 0. The next `end_frame` draws.
  - `stale_clears_last_good`: draw frame A, go stale for one frame, then submit frame B with `graphics.ready = false` and set the age to 0. Expect `end_frame` forwarded unchanged with `drawn.len() == 1`: A is never redrawn.
  - `stale_episode_logs_once`: make three stale `end_frame` calls and then one fresh one. Expect `logged_containing("heartbeat stale") == 1` and `logged_containing("heartbeat resumed") == 1`.
  - `detach_while_stale_then_reattach_draws`: go stale, call `feeder.writer.detach()`, `end_frame` (forwarded), then `feeder.submit(64)`, set the age to 0 and `end_frame`. Expect one draw, and `logged_containing("heartbeat resumed") == 1`.
- [ ] **Step 2: Write the failing harness tests** in `OpenXRLayerIsolation_test.cpp`, using `RunHarnessWithWatchdog(..., std::chrono::seconds {15})`:
  - `RustLayerIsolation.StaleHeartbeatForwards`: the steps are `GoodStep`, then a step with `mFeederSilence = 2500ms`, then `GoodStep`. Expect `frames.size() == 3`, `frames[0].mQuads.size() == 1`, `frames[1].mGameLayersForwardedUnchanged` true with `frames[1].mQuads` empty, and `frames[2].mQuads.size() == 1`.
  - `RustLayerIsolation.HeartbeatKeepsKneeboard`: the steps are `GoodStep`, then a step with `mFeederSilence = 2500ms` and `mHeartbeatDuringSilence = true`. Expect `frames[1].mQuads.size() == 1`.
- [ ] **Step 3: Run** `cargo nextest run -p okb-xr-layer kneeboard::` in `rust/`, the CMake build, and `ctest --test-dir build-tests -C RelWithDebInfo -R RustLayerIsolation` with the `OKB_REQUIRE_*` variables. Expected: the Rust tests FAIL to compile, and `StaleHeartbeatForwards` FAILS (`frames[1]` has a quad).
- [ ] **Step 4: Implement.** In `end_frame`, after the `has_feeder` block and before `maybe_get`, compute `heartbeat_stale(reader.heartbeat_ns(), (self.now_ns)())`.
  - If stale: if `!self.stale`, log `heartbeat stale: hiding the kneeboard`. Then set `stale = true`, set `last_good = None` and `return forward()`.
  - Otherwise, if `self.stale`: log `heartbeat resumed` and set `stale = false`.
  - Add the harness fields and the silence branch in the step loop.
- [ ] **Step 5: Run** the Step 3 commands, then the Gates. Expected: PASS, and every existing `RustLayerParity.*` and `RustLayerIsolation.*` test still passes.
- [ ] **Step 6: Commit:** `feat(okb-xr-layer): hide the kneeboard while the app heartbeat is stale (R3)`.

### Task 4: Frame-time budget in the layer

**Files:**
- Modify: `rust/crates/okb-xr-layer/src/kneeboard.rs` (`Kneeboard`, `end_frame`, `tests`, `Recording`)
- Modify: `rust/crates/okb-xr-layer/src/test_support.rs` (`fake_end_frame`)

**Interfaces:**
- Consumes: `Kneeboard::now_ns`, `test_support::{TEST_NOW_NS, test_now, logged_containing}` and `set_heartbeat_age` (Task 3), and `isolation::Budget` (Task 2).
- Produces: the `Kneeboard` field `budget: isolation::Budget`, and `pub(crate) fn over_budget(&self) -> bool`, which delegates to it. Phase 4 consumes it.
- Produces in tests: `Recording::render_ns: i64` (default 0), which `render_layers` adds to `TEST_NOW_NS`. Also a thread-local `RUNTIME_END_FRAME_NS: Cell<i64>` in `test_support.rs` (cleared by `setup()`), which `fake_end_frame` adds to `TEST_NOW_NS`.

- [ ] **Step 1: Write the failing tests** in `kneeboard.rs`'s `tests`, keeping the heartbeat fresh by setting the age to 0 before each `end_frame`:
  - `slow_frames_set_over_budget`: with `render_ns = 1_000_000`, after 9 worked frames `!kneeboard.over_budget()`, and after the 10th `over_budget()` is true. `logged_containing("over frame budget") == 1`.
  - `fast_frame_clears_over_budget`: run as above for 10 frames, then set `render_ns = 0` for one frame. Expect `!over_budget()`.
  - `forwarded_time_is_excluded`: with `render_ns = 0` and `RUNTIME_END_FRAME_NS = 10_000_000`, after 20 worked frames `!over_budget()`.
  - `early_forward_frames_do_not_count`: run 9 slow worked frames. Then make 3 stale frames (heartbeat age `STALE_AFTER_NS + 1`, so they forward early), reset the age to 0, and run 1 more slow worked frame. Expect `over_budget()`: the stale frames neither reset nor count.
- [ ] **Step 2: Run** `cargo nextest run -p okb-xr-layer kneeboard::` in `rust/`. Expected: FAIL to compile.
- [ ] **Step 3: Implement.** Take `start = (self.now_ns)()` at the top of `end_frame`. On the worked path, right before the final call into the runtime's `xrEndFrame` with the composed layers, call `self.budget.record((self.now_ns)() - start)`. If it returns `true`, log `over frame budget: {OVER_BUDGET_FRAMES} frames over {FRAME_BUDGET_NS} ns, last {n} ns`. No other path calls `record`.
- [ ] **Step 4: Run** the Step 2 command, then the Gates. Expected: PASS.
- [ ] **Step 5: Commit:** `feat(okb-xr-layer): time layer work per frame and flag a sustained overrun (R4)`.

### Task 5: App heartbeat tick

**Files:**
- Modify: `src/app/app-common/include/OpenKneeboard/InterprocessRenderer.hpp`, `src/app/app-common/InterprocessRenderer.cpp`
- Modify: `src/app/app-winui3/MainWindow.xaml.cpp` (`FrameTick`, line 334 onward)

**Interfaces:**
- Consumes: `SHM::Writer::Heartbeat` (Task 1).
- Produces: `void InterprocessRenderer::Heartbeat() noexcept`. It returns if `!mSHM`, and otherwise takes `const std::unique_lock lock(mSHM)` (blocking, per the spec's corrected App section) and calls `mSHM.Heartbeat()`.

- [ ] **Step 1: Confirm the threading assumptions, and stop if any fails.**
  - `KneeboardState.cpp:979` and `:995` (renderer reset and create) run on the UI thread, the same thread as `FrameTick`. This makes reading `mKneeboard->GetInterprocessRenderer()` without the kneeboard lock safe, and a null result is handled by the `if`.
  - Every use of `mSHM`'s lock in `InterprocessRenderer.cpp` (`:60`, `:337`) is on the UI thread, and no lock scope contains a `co_await`.
  - If any of these is false, report back without implementing, because the spec's blocking-lock decision depends on them.
- [ ] **Step 2: Implement** `InterprocessRenderer::Heartbeat()`. In `FrameTick`, after the `TraceLoggingWriteStart` and before `recursiveFrameLock`, add `if (auto ipc = mKneeboard->GetInterprocessRenderer()) { ipc->Heartbeat(); }`.
- [ ] **Step 3: Run** the CMake build (the app target included) and the Gates. Expected: build PASS, tests PASS. The app's tick has no automated test. The hardware checklist (Task 6) covers it.
- [ ] **Step 4: Commit:** `feat(app): stamp the SHM heartbeat on every frame tick`.

### Task 6: Docs and hardware checklist

**Files:**
- Modify: `docs/internals/rust-port-parity-contract.md` ("Changes deferred to later phases"), `docs/internals/rust-openxr-layer.md` (line 71 note, the 2a hard-kill item at line 82, and a new Phase 2c block after the Phase 2b block)

- [ ] **Step 1: Docs.**
  - In the parity contract, remove the "No watchdog" and "No per-frame time budget" bullets from "Changes deferred". Add under the Rust-only changes: the kneeboard hides after more than 2 s without an app heartbeat and returns when it resumes, and the layer logs a sustained overrun of 0.5 ms over 10 frames, without acting on it.
  - In `rust-openxr-layer.md`, update the "frozen on its last frame ... until Phase 2c" sentences.
  - Add the Phase 2c checklist block (Rust layer, `hello_xr` on D3D11, D3D12 and Vulkan2, debug stream captured for every run):
    - Hard-kill the app: the kneeboard disappears within about 2 to 3 seconds and `hello_xr` keeps running.
    - Restart the app: the kneeboard returns without restarting `hello_xr`.
    - Leave the app idle with no input for 1 minute: the kneeboard stays.
    - Suspend the app: the kneeboard disappears. Resume it: the kneeboard returns.
    - Open a large PDF and switch profiles: the kneeboard does not blink out.
    - The debug stream shows one `heartbeat stale` and one `heartbeat resumed` line per episode. Record any over-budget line and its numbers.
- [ ] **Step 2: Run** the Gates (to make sure nothing else moved). Expected: PASS.
- [ ] **Step 3: Commit:** `docs: Phase 2c parity contract and hardware checklist`.

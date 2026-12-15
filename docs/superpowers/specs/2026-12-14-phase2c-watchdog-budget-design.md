# Phase 2c: heartbeat watchdog (R3) and frame-time budget (R4)

Parent spec: `2026-11-22-rust-port-plugins-passthrough-design.md` (section 4.2 rules R1 to R5, section 5 "Phase 2"). Phase 2a (lock-free SHM v2) and Phase 2b (R1 GPU waits, R2 panics, R5 pass-through; `2026-12-12-phase2b-layer-hardening-design.md`) are done. This phase finishes the game-isolation rules.

## Intent

The game must never be hurt by OpenKneeboard, and the player must never be left looking at a kneeboard that no longer reflects a live app. After Phase 2b a hung or killed app leaves the kneeboard frozen on its last frame indefinitely. This phase makes the kneeboard disappear while the app is gone or stuck and return when the app is back (R3), and starts measuring what the layer costs the game's frame (R4) so a later phase can shed optional work on evidence.

## Goals

- G1. If the app's heartbeat is stale for more than 2 s, the layer forwards the game's layers unmodified (no kneeboard) until the heartbeat resumes. It is checked every frame; nothing is disabled or torn down, and the kneeboard returns on the first frame after the heartbeat resumes.
- G2. An idle but healthy app is never mistaken for a dead one: the app stamps the heartbeat on every frame-timer tick, including ticks that do not repaint.
- G3. The layer times its own work in `xrEndFrame`. After K = 10 consecutive worked frames over 0.5 ms it logs one line and raises an over-budget flag; the flag clears on the first worked frame under budget.
- G4. Fault-injection tests prove G1 to G3 in the harness and in unit tests, and a hardware run confirms nothing regressed.

## Non-goals

- Shedding or disabling anything on an overrun. R4 is log-and-flag only (owner decision, 2026-12-14). Passthrough masks arrive in Phase 4 and will read the flag; until then nothing consumes it.
- A process-liveness check on `feeder_process_id` from inside the game (owner decision, 2026-12-14: rejected as redundant with the app tick, and `OpenProcess` can fail across elevation or anti-cheat boundaries).
- Any change to the C++ layer. It ignores the heartbeat.
- Any change to the SHM v2 wire format. `heartbeat_ns` (offset 48, `AtomicI64`) already exists and the Rust writer already stamps it in `publish`.
- Thread CPU time. R4 uses a wall clock.

## Anti-goals

- A watchdog that hides a working kneeboard because the user stopped touching it. This is the failure the app tick exists to prevent.
- A new path where the game waits on the app. The watchdog is a read of one atomic and a clock read.
- Silent behavior: every stale episode and every over-budget episode is logged, and neither can flood the log.
- Counting the runtime's time as the layer's. R4 must not blame the layer for a slow `next.xrEndFrame`.

## Constraints

- 64-bit and 32-bit layer DLLs both get the change.
- `unsafe` stays in the boundary modules, each block with a `// SAFETY:` comment. The release profile stays `panic = unwind`.
- The watchdog and the timer run inside the R2 guard like all other `end_frame` work; a panic in them forwards and disables like any other.
- Phase 1 to 2b behavior must not change while the heartbeat is fresh and the frame is under budget: poses, sizes, formats, the last-good-frame fallback, the existing `RustLayerParity.*` and `RustLayerIsolation.*` tests.
- Both clocks are QPC nanoseconds (`steady_clock_now_ns` in `okb-shm/src/win32.rs`), so the layer and app agree on "now" without cross-process skew.
- The C++ app writes through the Rust writer via `okb-ffi` (`src/lib/SHM.cpp`, `Writer::Impl`, guarded by `mMutex`); the new call goes through the same path and lock.

## What the code does today

- Writer: `publish()` stamps `heartbeat_ns` only when a frame is published (`okb-shm/src/v2/writer.rs`). The app publishes only when `IsRepaintNeeded()` (`MainWindow.xaml.cpp`, frame tick, then `InterprocessRenderer::RenderNow`), so an idle app's heartbeat goes stale on its own.
- Reader: `okb-shm/src/v2/reader.rs` exposes `has_feeder`, `maybe_get`, `frame_count`; nothing reads `heartbeat_ns`.
- Layer: `Kneeboard::end_frame` (`okb-xr-layer/src/kneeboard.rs`) checks `has_feeder`, then `maybe_get`, then the Phase 2b ready/last-good logic, then composes and forwards. There is no timing.
- Graceful close clears `FEEDER_ATTACHED` (`Writer::detach`), so the layer already forwards in that case. Only a kill or hang leaves a stale frame.

## Approaches

Considered and decided in conversation (2026-12-14):

- **Heartbeat source.** (1) App-side tick from the frame timer. (2) Layer-side process check on `feeder_process_id`. (3) Both. Chosen: (1). It detects a kill and a hang with no change to the wire format; (2) misses a hang and can fail across elevation; (3) is redundant once (1) exists and adds tests and a game-process handle for little gain.
- **Watchdog action.** Forward per frame while stale and re-check each frame, versus disabling for the session. Chosen: forward per frame; R3 says "until it resumes", and a restarted app must get its kneeboard back without restarting the game.
- **R4 action.** (1) Measure, log, set a flag. (2) Disable the kneeboard on a sustained overrun. (3) Drop temporarily and recover. Chosen: (1). There is no optional work to shed before Phase 4, a one-off GPU stall or debugger pause must not hide the kneeboard for a session, and the 0.5 ms default is unmeasured against the real layer.

## Design

### App: heartbeat tick

- `okb-shm` `Writer::heartbeat(&self)`: stamps `heartbeat_ns` with `steady_clock_now_ns()`, `Ordering::Release`. Touches nothing else.
- `okb-ffi`: `okb_shm_writer_heartbeat(writer)`, same null and single-thread contract as the existing writer functions.
- `src/lib/SHM.cpp` `Writer::Heartbeat()`: like `SubmitFrame`, it requires the caller to hold the writer's lock (the `WriterStateMachine` checks `Locked`), no-ops without a writer, and calls the FFI function. Declared in the `SHM::Writer` header.
- `InterprocessRenderer::Heartbeat()`: no-ops without `mSHM`, else `const std::unique_lock lock(mSHM)` and `mSHM.Heartbeat()`. A blocking lock is correct here (corrected 2026-12-14 while planning; an earlier draft said `try_lock`): the writer is only used on the UI thread, and its lock is held only across synchronous calls (`InterprocessRenderer.cpp:60` and `:337`), never across a `co_await` or a message-loop pump, so a re-entered `FrameTick` (the comment at `MainWindow.xaml.cpp:340`) never finds it held. `try_lock` would be wrong: on a `std::mutex` the owning thread may not call it, and the writer's state machine requires `Unlocked` before `try_lock` (`SHM.cpp:166`).
- `MainWindow.xaml.cpp` `FrameTick`: call it on every tick, before the `mFrameInProgress` (line 345) and kneeboard-lock early returns, so a re-entered or busy tick still stamps; only a UI thread that stops running timer ticks goes stale. Reaching the renderer there must not need the kneeboard lock; the builder confirms how (for example a pointer cached when the renderer is created).

### Layer: watchdog

- `okb-shm` `Reader::heartbeat_ns() -> i64` returns the raw stamp. The layer decides staleness with its own clock in a pure function: a stamp of 0 (never stamped) or in the future (clock oddity) is not stale; otherwise stale when `now - stamp` exceeds the threshold. A fresh `FEEDER_ATTACHED` with a zero heartbeat is not stale.
- `Kneeboard::end_frame`: after the `has_feeder` check and before `maybe_get`, if the heartbeat is stale: clear `last_good`, log once for the episode, and `forward()`. Skipping `maybe_get` means no handle duplication or session-change work happens while stale; both happen on the first frame after resume.
- Episode logging: one line when entering stale, one when leaving. Neither repeats per frame.
- The clock is injectable in `Kneeboard` (a function returning now in ns) so unit tests never sleep.

### Layer: budget

- Time each `end_frame` call with the same injectable clock, and subtract the time spent inside `next.end_frame`, so only the layer's own work counts.
- Only frames where the layer did work count (the path reached composition). Early forwards (no feeder, stale, empty, pending with no last-good) neither count nor reset the run.
- State: a run counter of consecutive over-budget worked frames and a `bool over_budget`. Run reaches K: set the flag, log one line. A worked frame at or under budget: reset the run, clear the flag.
- The flag is exposed as `pub(crate) fn over_budget(&self) -> bool` for Phase 4 and for tests. Nothing in this phase reads it for behavior.
- The over-budget log is at most once per layer instance (like a disable), even if the flag toggles.

### Constants

`STALE_AFTER_NS = 2_000_000_000`, `FRAME_BUDGET_NS = 500_000`, `OVER_BUDGET_FRAMES = 10`, defined together in one place in `okb-xr-layer` (placement my call).

The stale threshold is 2 s, not the parent spec's 500 ms default (owner decision, 2026-12-14): a busy app (opening a large PDF, switching profiles) can block its UI thread for more than 500 ms, and a kneeboard that blinks out then looks like a bug, while a frozen kneeboard lingering about 2 s after a kill is harmless.

## Tests

Unit (Rust, injectable clock):
- `fresh_heartbeat_draws`, `stale_heartbeat_forwards`, `resumed_heartbeat_draws_again`, `zero_heartbeat_is_not_stale`, `future_heartbeat_is_not_stale`, `stale_clears_last_good`, `stale_episode_logs_once`.
- `over_budget_after_k_frames`, `under_budget_frame_resets_run`, `forwarded_time_is_excluded`, `early_forward_frames_do_not_count`, `over_budget_logs_once`.
- A `Writer::heartbeat` test in `okb-shm` (the stamp advances, nothing else changes) and an FFI test.

Harness fault injection (`OpenXRLayerIsolation_test.cpp`, Rust layer only): a script step where the feeder stops stamping for more than 2 s while staying attached (real time; about 2.5 s per graphics API, inside the existing 10 s hang watchdog), then resumes. Assert: the stale frames come back with the game's layers unmodified and no quads; the first frame after resume has quads again; the process is alive; the run finishes inside the watchdog timeout. A second scenario: a feeder that only calls the new heartbeat (no new frames) keeps the kneeboard on screen.

Hardware (add to the Phase 2c block in `docs/internals/rust-openxr-layer.md`): hard-kill the app, the kneeboard disappears within about 2 to 3 seconds and `hello_xr` keeps running; restart the app, it returns; leave the app idle for a minute with no input, the kneeboard stays; suspend the app, it disappears, resume, it returns; capture the debug stream and check the stale and over-budget lines read sensibly and record the over-budget numbers seen on real hardware.

Docs: update `rust-port-parity-contract.md` ("No watchdog", "No per-frame time budget" move out of "Changes deferred") and the Phase 2b note in `rust-openxr-layer.md` that says a killed app leaves a frozen frame.

## Risks

- The app tick lives on the UI thread's timer. A UI thread blocked for more than 2 s hides the kneeboard until it recovers. That is intended (a UI blocked that long is a stuck app), but such a stall in the app will now be visible in game.
- 2 s and 0.5 ms are not measurements. The hardware run exists to give real numbers before either becomes a hard limit.
- A new layer paired with an app that lacks the tick would hide the kneeboard when idle. App and layer ship together, so this is a packaging constraint, not a code path.

## Left to the builder

- The exact line in the frame-tick handler for the app tick.
- How the injectable clock is threaded (a field, a generic, or a function pointer), as long as tests never sleep.
- Names of the test seams, and how the harness feeder stops stamping.

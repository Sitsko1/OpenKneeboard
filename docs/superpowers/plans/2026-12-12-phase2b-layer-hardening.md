# Phase 2b: Rust OpenXR Layer Hardening Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The Rust OpenXR layer never queues a wait on an app fence (R1), never aborts on a panic (R2), and forwards the game's calls unmodified on any unknown state (R5), with a per-instance Vulkan state so VR re-entry keeps the kneeboard.

**Architecture:** Each backend gains a CPU poll of the app's per-texture fence. `Kneeboard` keeps a `last_good` frame snapshot and draws it when the newest frame's fence is not ready. `guard` in `lib.rs` becomes a catch-and-disable wrapper with a per-entry-point forwarding fallback. The Vulkan globals move into the per-instance `LayerState`. Fault-injection tests land first, in the C++ harness and the Rust unit tests, so each fix arrives with a test that fails on Phase 2a code.

**Tech Stack:** Rust (`rust/crates/okb-xr-layer`, `okb-shm`), the `windows` and `ash` crates, the C++ GoogleTest harness in `src/tests/OpenXRLayerHarness.{hpp,cpp}`, CMake, `cargo nextest`.

**Spec:** `docs/superpowers/specs/2026-12-12-phase2b-layer-hardening-design.md` (parent: `2026-11-22-rust-port-plugins-passthrough-design.md`, sections 4.2 and 5).

## Global Constraints

- No wait on an app-owned fence is ever queued on the game's GPU queues; the CPU test is `completed_value >= fence_in` (spec R1). Waits on the layer's own fences stay.
- A panic never aborts the process: the release profile stays `panic = unwind` (do not add `panic = "abort"`). On a panic or a poisoned lock the layer disables itself for the instance, logs one line to the debug stream, and forwards the game's call unmodified (R2, R5).
- The disabled flag is cleared by the next `xrCreateApiLayerInstance`.
- Both the 64-bit and the 32-bit layer DLLs get every change.
- Phase 1 behavior that still applies is unchanged: the `RustLayerParity.*` scripts pass unmodified, except the tests this plan flips (Tasks 7 and 8).
- `unsafe` stays in the boundary modules, each block with a `// SAFETY:` comment. US English in docs and comments.
- Out of scope: R3 and R4 (Phase 2c), the C++ layer, the app-side `Flush()`, a private frame copy.
- Verification commands (run from the worktree root unless noted): `cargo nextest run --workspace` and `cargo clippy --workspace --all-targets -- -D warnings` in `rust/`, each with `--target x86_64-pc-windows-msvc` and `--target i686-pc-windows-msvc`; `cargo fmt --check` in `rust/`; `cmake --build build-tests --config RelWithDebInfo --parallel`; `ctest --test-dir build-tests -C RelWithDebInfo` with `OKB_REQUIRE_D3D11_HARNESS=1 OKB_REQUIRE_D3D12_HARNESS=1 OKB_REQUIRE_VULKAN_HARNESS=1`. "Gates" below means all of these. Do not run any of them while OpenKneeboard is running (the layer harness skips itself).

## Review Focus

- **The app dies before signaling its very first frame** (no `last_good` yet): the kneeboard draws nothing, the game's frame is forwarded unmodified, no hang. Pinned in Task 2 (`pending_first_frame_forwards_unmodified`).
- **The canvas is resized while a frame is pending** (the pending frame's texture or fence handle differs from the cached one): `last_good` is no longer redrawable, so nothing is drawn, with no reopen of stale handles and no panic. Pinned in Task 2 (`pending_after_handle_change_draws_nothing`).
- **The app restarts (new SHM session) while `last_good` is held:** the old frame is never drawn. Pinned in Task 2 (`session_change_clears_redraw`).
- **`fence_in` is negative or zero in the SHM frame:** a negative value is never ready (no wrap to a huge `u64`, no panic); zero is ready. Pinned in Task 3 (`fence_ready_rejects_negative`).
- **A panic while the `STATE` lock is held, and then more calls from the game:** later calls forward unmodified, nothing unwraps a poisoned lock. Pinned in Task 6 (`poisoned_state_lock_forwards`).
- **A game destroys its Vulkan instance and creates another, or creates the device first:** the second instance works; device-before-instance forwards and disables only that instance. Pinned in Task 7.

---

### Task 1: Fault-injection harness (a frame whose fence never signals)

**Files:**
- Modify: `src/tests/OpenXRLayerHarness.hpp` (`HarnessStep`), `src/tests/OpenXRLayerHarness.cpp` (the feeder step near the `writer.BeginFrame()` call, about line 1820)
- Create: `src/tests/OpenXRLayerIsolation_test.cpp`; modify `src/tests/CMakeLists.txt` to add it

**Interfaces:**
- Produces: `HarnessStep::mSignalFence` (`bool`, default `true`). When `false`, the feeder publishes the frame (`writer.SubmitFrame`) without calling `Signal` on the shared fence. Used by every R1 task.
- Produces: `RunHarnessWithWatchdog(layer, script, std::chrono::seconds timeout)` in the new test file: runs `RunHarness` on a worker thread; on timeout it prints `HANG: <test name>`, records a gtest failure and calls `std::_Exit(1)` so a hang cannot wedge CI. Returns the frames otherwise.

- [ ] **Step 1: Add `mSignalFence` and make the feeder honor it.** The `Signal` and `Flush` calls run only when it is true; `SubmitFrame` always runs.
- [ ] **Step 2: Write the failing tests** in `OpenXRLayerIsolation_test.cpp`, parametrized over `HarnessGraphicsApi` (D3D11, D3D12, Vulkan), Rust layer only: `RustLayerIsolation.UnsignaledFenceDoesNotStall`. Script: step 0 good, step 1 `mSignalFence = false`, step 2 good. Assert: the run finishes inside 10 s; three frames come back; frame 1 still has one quad (the kneeboard stays up on the last good frame, which is the Approach 2 fallback). Also `RustLayerIsolation.UnsignaledFirstFrameForwards`: step 0 unsignaled: finishes, `mGameLayersForwardedUnchanged` is true, no quads.
- [ ] **Step 3: Run** `ctest --test-dir build-tests -C RelWithDebInfo -R RustLayerIsolation` with the `OKB_REQUIRE_*` variables. Expected: FAIL (the watchdog prints `HANG` for each API on the Phase 2a layer). If an API does not hang, make the fake runtime wait for the game queue to go idle at the end of `xrEndFrame` (it already reads back pixels) before accepting that API.
- [ ] **Step 4: Commit:** `test(harness): a frame whose fence never signals, with a hang watchdog`. Mark the three failing tests `DISABLED_` in this commit so the tree stays green; Tasks 3 to 5 enable one API each.

### Task 2: `last_good` fallback in `Kneeboard`

**Files:**
- Modify: `rust/crates/okb-xr-layer/src/graphics.rs`, `rust/crates/okb-xr-layer/src/kneeboard.rs` (`end_frame`, struct `Kneeboard`, the `Recording` test graphics)

**Interfaces:**
- Produces (`trait Graphics`): `fn frame_ready(&mut self, frame: &okb_shm::Frame) -> bool` (opens and caches the frame's per-index fence, polls it, never waits) and `fn can_redraw(&self, frame: &okb_shm::Frame) -> bool` (true only if the cached texture and fence for `frame.index` still have `frame.texture` and `frame.fence` as their handles).
- Produces (`Kneeboard`): field `last_good: Option<okb_shm::Frame>`.

- [ ] **Step 1: Write the failing unit tests** in `kneeboard.rs`'s `tests` module, with `Recording` gaining `ready: bool` and `redrawable: bool` fields and recording `render_layers` with the frame's `fence_in` (so the tests can tell which frame was drawn): `late_frame_draws_last_good` (frame 1 ready, frame 2 pending: the second `end_frame` renders frame 1), `pending_first_frame_forwards_unmodified`, `pending_after_handle_change_draws_nothing` (`redrawable = false`), `session_change_clears_redraw`, `ready_frame_replaces_last_good`.
- [ ] **Step 2: Run** `cargo nextest run -p okb-xr-layer kneeboard::` in `rust/`. Expected: FAIL to compile (the trait methods are missing).
- [ ] **Step 3: Implement.** Add the two trait methods. In `Kneeboard::end_frame`, after `maybe_get` returns a non-empty frame: if `frame_ready`, store `frame.clone()` in `last_good` and continue with `frame`; else if `last_good` is `Some(g)` and `can_redraw(&g)`, continue with `g` (everything after this point already reads config, layers, index and handles from the chosen frame); else `forward()`. Set `last_good = None` when `has_feeder()` is false. `Recording` implements the methods from its two fields.
- [ ] **Step 4: Run** the same command. Expected: PASS.
- [ ] **Step 5: Commit:** `feat(okb-xr-layer): draw the last completed frame while the newest is pending`.

### Task 3: D3D11 backend (poll, no wait)

**Files:**
- Modify: `rust/crates/okb-xr-layer/src/d3d11/shm_client.rs`, `d3d11/graphics.rs`, `d3d11/renderer.rs` (the `ctx.Wait` at about line 50), `d3d11/tests.rs`
- Modify: `src/tests/OpenXRLayerIsolation_test.cpp` (re-enable the D3D11 instances)

**Interfaces:**
- Consumes: Task 2's trait methods.
- Produces: `ShmClient::fence_ready(&mut self, frame: &Frame) -> bool` and `ShmClient::can_redraw(&self, frame: &Frame) -> bool` in `d3d11/shm_client.rs`; the fence-opening code of `map` moves into a private helper both use. `fence_ready` is `u64::try_from(frame.fence_in).is_ok_and(|v| fence.GetCompletedValue() >= v)`.

- [ ] **Step 1: Tests.** In `d3d11/tests.rs`: `fence_ready_rejects_negative` (a real `ID3D11Fence` at value 5: `fence_in = -1` is not ready, 5 is ready, 6 is not, 0 is ready) and `renderer_queues_no_fence_wait` (render a ready frame; the test fence's wait count stays 0). Enable the D3D11 instance of the Task 1 tests.
- [ ] **Step 2: Run** the new D3D11 unit tests and `ctest -R RustLayerIsolation.*D3D11`. Expected: FAIL.
- [ ] **Step 3: Implement** the two `ShmClient` methods, wire them into the `Graphics` impl in `d3d11/graphics.rs`, and delete the `ctx.Wait(frame.fence, frame.fence_in)` call. Drop `fence` and `fence_in` from `MappedFrame` if nothing else reads them.
- [ ] **Step 4: Run** the Step 2 commands, then the Gates. Expected: PASS.
- [ ] **Step 5: Commit:** `feat(okb-xr-layer): D3D11 polls the app fence and never queues a wait on it`.

### Task 4: D3D12 backend (poll, no wait)

**Files:**
- Modify: `rust/crates/okb-xr-layer/src/d3d12/shm_client.rs`, `d3d12/graphics.rs`, `d3d12/renderer.rs` (the `queue.Wait` at about line 148), `d3d12/tests.rs`; `src/tests/OpenXRLayerIsolation_test.cpp`

**Interfaces:**
- Consumes: Task 2's trait methods. Produces: the same two `ShmClient` methods as Task 3, with the same `fence_ready` rule, on `ID3D12Fence`.
- The layer's own per-image fences and their waits in `renderer.rs` are unchanged.

- [ ] **Step 1: Tests:** the D3D12 versions of `fence_ready_rejects_negative` and `renderer_queues_no_fence_wait` (the test queue's wait count stays 0); enable the D3D12 Task 1 instance.
- [ ] **Step 2: Run** them. Expected: FAIL.
- [ ] **Step 3: Implement** as in Task 3 for D3D12, deleting `self.queue.Wait(frame.fence, frame.fence_in)`.
- [ ] **Step 4: Run** the Step 2 commands, then the Gates. Expected: PASS.
- [ ] **Step 5: Commit:** `feat(okb-xr-layer): D3D12 polls the app fence and never queues a wait on it`.

### Task 5: Vulkan backend (poll, no wait)

**Files:**
- Modify: `rust/crates/okb-xr-layer/src/vulkan/shm_client.rs`, `vulkan/graphics.rs`, `vulkan/renderer.rs` (the submit at about lines 200 to 220), `vulkan/tests.rs`; `src/tests/OpenXRLayerIsolation_test.cpp`

**Interfaces:**
- Consumes: Task 2's trait methods. Produces: the two `ShmClient` methods with `fence_ready` implemented as `vkGetSemaphoreCounterValue(imported_timeline_semaphore) >= fence_in`, with the same negative-value rule.

- [ ] **Step 1: Tests:** the Vulkan versions of `fence_ready_rejects_negative` and `submit_has_no_app_semaphore_wait` (the recorded `VkSubmitInfo` has zero wait semaphores); enable the Vulkan Task 1 instance.
- [ ] **Step 2: Run** them. Expected: FAIL.
- [ ] **Step 3: Implement** as in Task 3 for Vulkan; remove `wait_semaphores` and the `TimelineSemaphoreSubmitInfo` wait values from the submit. The image `vk::Fence` handling stays.
- [ ] **Step 4: Run** the Step 2 commands, then the Gates. Expected: PASS. All `RustLayerIsolation.*` now run enabled and pass.
- [ ] **Step 5: Commit:** `feat(okb-xr-layer): Vulkan polls the app semaphore and never queues a wait on it`.

### Task 6: R2 guard, disable flag, lock recovery

**Files:**
- Modify: `rust/crates/okb-xr-layer/src/lib.rs` (`guard`, every `extern "system"` entry point, `next`, `set_kneeboard`, `take_kneeboard`, `record_vulkan`'s locks), `rust/crates/okb-xr-layer/src/test_support.rs`, `rust/crates/okb-xr-layer/src/tests.rs`
- Create: `rust/crates/okb-xr-layer/src/fault.rs` (test-only panic injection)

**Interfaces:**
- Produces in `lib.rs`: `pub(crate) static DISABLED: AtomicBool`; `fn disable(reason: &str)` (sets it, logs `"disabled: {reason}"` once per instance); `fn lock<T>(m: &Mutex<T>) -> MutexGuard<'_, T>` (recovers with `PoisonError::into_inner`); `fn guard<R: Copy>(forward: impl FnOnce() -> R, body: impl FnOnce(&Forwarded<R>) -> R) -> R`, where `Forwarded<R>` is a `Cell<Option<R>>` the body sets right after it calls the next layer. If `DISABLED` is set, `guard` calls `forward()`. If `body` panics, `guard` calls `disable`, then returns the recorded result if `Forwarded` is set (never calls the next layer twice) and `forward()` otherwise.
- Produces in `fault.rs`: `#[cfg(test)] pub(crate) fn inject(point: &'static str)` (arms a one-shot panic) and `pub(crate) fn maybe_panic(point: &'static str)`, which is a no-op outside `cfg(test)`; each entry point calls it first, with its own name.
- Consumes: nothing from earlier tasks.

- [ ] **Step 1: Write the failing tests** in `tests.rs`: `panic_in_each_entry_point_forwards` (loop over `xrCreateSession`, `xrDestroySession`, `xrDestroyInstance`, `xrEndFrame`, `xrCreateVulkanInstanceKHR`, `xrCreateVulkanDeviceKHR`, `xrGetInstanceProcAddr`: arm the panic, call, assert the fake next layer saw exactly one forwarded call with the game's original arguments and the process is alive); `disabled_layer_forwards_everything` (after a panic every later `xrEndFrame` forwards the game's original `frame_end_info` pointer and layers pointer); `new_instance_clears_disabled`; `poisoned_state_lock_forwards` (panic while `STATE` is held, then `xrEndFrame` forwards); `panic_in_end_frame_forgets_kneeboard` (the `Recording` graphics' drop count stays 0).
- [ ] **Step 2: Run** `cargo nextest run -p okb-xr-layer` in `rust/`. Expected: FAIL (the aborting `guard`).
- [ ] **Step 3: Implement** the interfaces above. In `xr_end_frame`, run `kneeboard.end_frame` inside its own `catch_unwind`; on a panic `mem::forget` the kneeboard, call `disable`, and forward the original `frame_end_info`. Replace each `STATE.lock().unwrap()` and `VULKAN.lock().unwrap()` with `lock(&STATE)` and `lock(&VULKAN)`; a missing next-layer function pointer (`.expect("xr...")` on `next.*`) returns `xr::Result::ERROR_FUNCTION_UNSUPPORTED` and calls `disable`. Clear `DISABLED` in `xrCreateApiLayerInstance`.
- [ ] **Step 4: Run** the Step 2 command and the Gates. Expected: PASS.
- [ ] **Step 5: Commit:** `feat(okb-xr-layer): a panic disables the layer and forwards instead of aborting`.

### Task 7: Per-instance Vulkan state

**Files:**
- Modify: `rust/crates/okb-xr-layer/src/lib.rs` (`VulkanGlobals`, `VULKAN`, `HAVE_VULKAN_ENABLE2`, `record_vulkan`, `LayerState`, `xrCreateApiLayerInstance`, `xrDestroyInstance`), `rust/crates/okb-xr-layer/src/test_support.rs`, `rust/crates/okb-xr-layer/src/tests.rs`

**Interfaces:**
- Consumes: Task 6's `disable`, `lock`, `guard`.
- Produces: `LayerState.vulkan: VulkanGlobals` (fresh at instance creation, dropped with it). `HAVE_VULKAN_ENABLE2` moves into `LayerState` as `have_vulkan_enable2: bool` unless the builder finds it only records what the loader reported (then it may stay global; say so in the commit message).

- [ ] **Step 1: Flip and add tests** in `tests.rs`: `second_vulkan_instance_terminates` becomes `vulkan_instance_after_destroy_works` (create, destroy, create again: the second creation merges extensions like the first and the state machine starts at `NoVkEnable2`); `device_before_instance_terminates` becomes `device_before_instance_forwards_and_disables` (the call is forwarded unmodified and `DISABLED` is set); `second_vulkan_device_terminates` becomes `second_vulkan_device_forwards_and_disables`; add `overlapping_vulkan_instances_disable_only_the_new_one`.
- [ ] **Step 2: Run** `cargo nextest run -p okb-xr-layer` in `rust/`. Expected: FAIL.
- [ ] **Step 3: Implement.** Move the three globals into `LayerState`; `record_vulkan` returns `Result<(), UnexpectedState>` and its callers call `disable` and forward on `Err`, replacing the `panic!`.
- [ ] **Step 4: Run** the Step 2 command and the Gates. Expected: PASS.
- [ ] **Step 5: Commit:** `feat(okb-xr-layer): per-instance Vulkan state, so VR re-entry keeps the kneeboard`.

### Task 8: R5 pass-through for the remaining kept crashes

**Files:**
- Modify: `rust/crates/okb-xr-layer/src/kneeboard.rs` (atlas overrun, `expect` calls on swapchain creation and `check`), `rust/crates/okb-xr-layer/src/vulkan/graphics.rs` and `vulkan/renderer.rs` (format fallback, second `CreateSwapchain`, releasing an inactive swapchain), `rust/crates/okb-xr-layer/src/tests.rs`, `vulkan/tests.rs`, `src/tests/OpenXRLayerParity_test.cpp` (the `FormatFallback` and `AtlasResize` expectations)

**Interfaces:**
- Consumes: Task 6's `disable`. Produces: `Kneeboard::end_frame` returns the forwarded result (never panics) for each case in the spec's R5 list: an atlas index past its atlas, a runtime without `VK_FORMAT_B8G8R8A8_SRGB`, a second Vulkan swapchain while one is active, releasing an inactive Vulkan swapchain's resources, and a failed swapchain or OpenXR call inside the kneeboard. Each case calls `disable` with its own reason string.

- [ ] **Step 1: Flip and add tests.** Each kept-crash test in `rust/crates/okb-xr-layer/src/vulkan/tests.rs` and `tests.rs` that asserts a panic or termination becomes a test asserting "forwards unmodified and `DISABLED` is set", named `<old name>_forwards_and_disables`. Add `atlas_overrun_forwards_and_disables` (a frame that adds a layer without changing the texture size) in `kneeboard.rs`. Change `RustLayerParity.FormatFallback/Vulkan` to expect a pass-through with no quads for a runtime that does not list the format.
- [ ] **Step 2: Run** the Rust tests and `ctest -R RustLayerParity`. Expected: FAIL.
- [ ] **Step 3: Implement.** Replace each `expect`, `assert!` and `panic!` on these paths with an early `disable(...)` and `forward()`. The remaining `expect` calls inside the kneeboard's own GPU work stay: Task 6's guard catches them.
- [ ] **Step 4: Run** the Step 2 commands and the Gates. Expected: PASS.
- [ ] **Step 5: Commit:** `feat(okb-xr-layer): unknown runtime state forwards unmodified and disables the layer`.

### Task 9: Docs and the hardware check

**Files:**
- Modify: `docs/internals/rust-port-parity-contract.md` (move every fixed item out of "Known quirks" and "Changes deferred to Phase 2"), `docs/internals/rust-openxr-layer.md` (remove the Vulkan-second-instance warning at the top; add a Phase 2b checklist block and a Results entry)

- [ ] **Step 1: Docs.** Update the parity contract. Add the Phase 2b checklist block (Rust layer only): `hello_xr` on D3D11, D3D12 and Vulkan2 behaving as in the Phase 2a results table, including hard kill and restart, watching for a late-app glitch under load; a Vulkan game that re-enters VR several times (X-Plane 12 is installed): the kneeboard returns on every entry, with no crash; optionally suspend the app right after a frame is published and confirm the game keeps running with the last frame on screen.
- [ ] **Step 2: Run the Gates one last time** on both targets. Expected: all green.
- [ ] **Step 3: Commit:** `docs: Phase 2b checklist and parity contract updates`.
- [ ] **Step 4: Hardware test** (needs the owner in the headset): run the checklist and record the results under "Results", as for Phase 2a.

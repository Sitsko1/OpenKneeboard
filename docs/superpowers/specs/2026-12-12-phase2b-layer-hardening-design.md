# Phase 2b: Rust OpenXR layer hardening (R1 GPU waits, R2, R5)

Parent spec: `2026-11-22-rust-port-plugins-passthrough-design.md` (section 4.2 rules R1 to R5, section 5 "Phase 2" with the owner's 2026-12-02 decisions). Phase 2a (the lock-free SHM v2 format) is done and hardware-tested.

## Intent

The game must never stall, hang or crash because of OpenKneeboard. Phase 2a removed the CPU wait on the app. Phase 2b removes the other ways the Rust layer can take the game down: the GPU waits on fences the app may never signal (R1), panics and crashes that cross into the game (R2), and unexpected runtime state (R5). Worst case after this phase: the kneeboard shows a stale frame, or disappears for the rest of the session. The game keeps running.

## Goals

- G1. No wait on an app-owned fence is ever queued on the game's GPU queues (D3D11, D3D12, Vulkan).
- G2. If the newest frame is not yet complete, the layer draws the last completed frame instead. If there is none, it draws nothing.
- G3. A panic in any layer entry point, or a poisoned lock, never aborts the process. The layer disables itself for the rest of the instance and forwards the game's calls unmodified (R2).
- G4. Any unknown or unsupported runtime state forwards the game's call unmodified and disables the layer (R5). This replaces every kept "terminates the game" quirk in the parity contract.
- G5. The Vulkan state is per-instance, so a game that creates a new Vulkan instance for each VR entry keeps its kneeboard on every entry.
- G6. Fault-injection tests prove G1 to G4 in the harness, and a hardware test confirms nothing regressed.

## Non-goals

- R3 (heartbeat watchdog) and R4 (per-frame time budget): Phase 2c.
- Any change to the C++ layer. It keeps only the v2 reader (owner decision, 2026-12-02).
- The app-side `Flush()` after `Signal` in `InterprocessRenderer::SubmitFrame`. It would shrink the window for every layer, but it is an app change; raise it separately.
- A private GPU copy of each frame (see Approaches).
- Fixing other kept quirks that do not crash or hang the game (for example the atlas cache key, if the fix is not needed to stop a crash). They stay in the parity contract.

## Anti-goals

- Any new path where the game waits on the app without a bound.
- A layer that hides a failure by silently skipping work forever. Every disable logs one line (the reason) to the debug stream, once.
- Dropping or destroying GPU objects in a state the layer no longer understands after a panic.

## Constraints

- The layer ships as 64-bit and 32-bit DLLs; both get the change.
- `unsafe` stays in the boundary modules, each block with a `// SAFETY:` comment.
- The release profile is the default `panic = unwind`; do not set `panic = "abort"` for the layer (R2).
- The Phase 1 behavior that still applies must not change: layer poses, sizes, swapchain formats on the working path. The Phase 1 harness parity scripts (`RustLayerParity.*`) pass unchanged, except the tests that pin a quirk this phase removes (listed below).
- Waits on the layer's own fences (the swapchain-image fences in D3D12 and Vulkan, and the waits when the layer's resources are destroyed) stay. They wait for the game's own queue work, not for the app.

## What the code does today

- All three backends queue a wait on `fence_in` for the app's per-texture shared fence: `ctx.Wait` (D3D11), `queue.Wait` (D3D12), and a timeline-semaphore wait in the submit (Vulkan, `renderer.rs`).
- The app copies the canvas into texture `index`, queues `Signal(fence[index], n)` on its immediate context without a flush, and then publishes the frame. A hard kill between the publish and the GPU's execution of the signal means the fence never reaches `n`, and the game's queue waits forever.
- The layer samples the app's shared textures directly. The SHM client caches one texture, view and fence per swapchain index (`SWAPCHAIN_LENGTH` of them).
- `guard()` in `lib.rs` aborts on a panic. Locks are `lock().unwrap()`, so a panic while one is held makes every later call panic. `record_vulkan` panics when the Vulkan state machine is in an unexpected state, and `VULKAN` is process-wide and never reset.

## Approaches considered for R1 (decided: Approach 2)

1. **Private copy.** Copy each completed frame into a layer-owned texture and always draw from that. The most robust option. It costs about 36 MB of VRAM, one GPU copy per new frame and new copy and barrier code in every backend.
2. **Fall back to the last completed frame's texture (chosen).** Poll the fence on the CPU. If it has reached `fence_in`, draw the new frame and remember it. If not, draw the remembered frame, whose texture the app is not writing to, because the app writes the next frame into the other texture. No extra VRAM and no copy. Weakness: if the app is only late (not dead), it can start overwriting the remembered texture while the layer's already-submitted draw is still reading it, giving one glitched frame, never a stall. Move to Approach 1 only if hardware testing shows this glitch.
3. **Skip the kneeboard while the fence is pending.** The simplest. Rejected by the owner: the kneeboard would flicker whenever the app is late.

R2 alternatives: keep the abort (the C++ `fatal()` behavior), or catch the panic and disable the layer. Chosen: disable and pass through, because the goal is that failures never crash the game.

## Design

### R1: no queued waits on app fences

- A new `FenceReady` check per backend, run on the CPU in the layer's SHM-read step, before any GPU work for the frame:
  - D3D11 and D3D12: `GetCompletedValue() >= fence_in` on the shared fence.
  - Vulkan: `vkGetSemaphoreCounterValue(semaphore) >= fence_in` on the imported timeline semaphore (the layer already enables `timelineSemaphore`).
- The kneeboard keeps a `last_good` snapshot: the whole frame (its config, layers, texture index, handles and `fence_in`) from the last frame it drew whose fence was ready. A frame is drawn from its own snapshot, so geometry and texture always match.
- Per frame: read the newest frame. If its fence is ready, draw it and set `last_good` to it. If not, and `last_good` exists and its cached resources are still valid, draw `last_good`. Otherwise draw nothing. The wait calls (`ctx.Wait`, `queue.Wait`, the semaphore wait entry in the Vulkan submit) are removed. The layer never queues a wait on an app fence, including for a ready one, because a ready one needs no wait.
- `last_good` is cleared when the SHM session changes (the existing `drop_if_session_changed` path), when the texture or fence handle for its index changes, and on session destroy.
- Vulkan: the submit drops the semaphore wait for the app's semaphore. The layer's own image fences are unchanged.

### R2: panics and locks

- `guard` takes a per-entry-point fallback, replacing the abort: on a panic it sets the disabled flag, logs the reason once, and runs the fallback, which forwards the game's original arguments to the next layer. For `xrEndFrame` the fallback forwards the original `frame_end_info` (the layer never mutates the game's struct).
- A panic inside `xrEndFrame`'s kneeboard work leaks the kneeboard (`mem::forget`) instead of dropping it, so no GPU teardown runs in an unknown state.
- Once disabled, every hooked entry point forwards straight to the next layer. The flag lives with the instance and is cleared by the next `xrCreateApiLayerInstance`.
- `STATE` and `VULKAN` locks recover from poisoning (`PoisonError::into_inner`) and treat a poisoned lock as "disable". No `unwrap()` on a lock remains in an entry point.
- `expect()` calls on the next layer's function pointers become checked: a missing pointer forwards an `ERROR_FUNCTION_UNSUPPORTED` result (or the safest equivalent) and disables the layer.
- HRESULT and `vk::Result` failures that today `expect()` inside the kneeboard's own work are panics caught by the guard (that is the point of R2); no behavior change beyond "disable and pass through".

### R5: pass-through on unknown state

Each of these forwards the game's call unmodified and disables the layer, instead of terminating:

- an unexpected Vulkan state transition (`record_vulkan`) and device-before-instance;
- a runtime that does not list `VK_FORMAT_B8G8R8A8_SRGB` (the unnegotiated Vulkan format);
- a second `CreateSwapchain` while one is active, and releasing an inactive swapchain's resources, in Vulkan;
- the atlas cache indexing past its atlas (the "frame adds a layer without changing texture size" crash);
- a frame whose texture size or layer count the layer cannot handle;
- a missing or unsupported OpenXR function or extension the layer relies on.

### G5: per-instance Vulkan state

`VulkanGlobals` (state machine, `vkGetInstanceProcAddr`, allocator) moves into the per-instance `LayerState` and is created fresh at `xrCreateApiLayerInstance`. It is dropped with the instance, so a second `xrCreateVulkanInstanceKHR` after the first instance was destroyed works. `HAVE_VULKAN_ENABLE2` moves with it. A second Vulkan instance created while the first still exists (no destroy in between) is outside the contract: it forwards unmodified and disables the layer for the new instance only.

### Tests

- **Harness fault injection (new):** the fake runtime or test-feeder publishes a frame whose fence never signals, on D3D11, D3D12 and Vulkan. Pass: `xrEndFrame` returns within the frame budget on every call, the kneeboard shows the last completed frame (or nothing before the first one), and no wait on the app fence is recorded. This must fail on the Phase 2a code (the fake runtime must really wait on the fence, as the real driver does).
- **Late app:** frame n pending, then complete: the layer draws n-1 and then n, with no stall (unit test with the `Recording` graphics).
- **Panic injection:** a test-only hook panics inside each hooked entry point. Pass: the call returns the next layer's result, later calls forward unmodified, the process stays up, and a new instance re-enables the layer.
- **Poisoned locks:** a panic while `STATE` is held does not break later calls.
- **Quirk tests that flip:** `second_vulkan_instance_terminates` becomes "a second instance after destroy works and draws"; `device_before_instance_terminates` becomes "forwards and disables". Other pinned crash tests (atlas overrun, Vulkan second swapchain, format fallback) become pass-through tests. Update `rust-port-parity-contract.md`: move each fixed item out of "Known quirks" and out of "Changes deferred to Phase 2".
- **Gates:** the same as Phase 2a: `ctest` with `OKB_REQUIRE_{D3D11,D3D12,VULKAN}_HARNESS=1`, `cargo nextest` on both targets, clippy on both, fmt.

### Hardware check

A Phase 2b checklist block in `docs/internals/rust-openxr-layer.md`, run with the Rust layer:

- `hello_xr` on D3D11, D3D12 and Vulkan2: the kneeboard looks and behaves as in Phase 2a, including a hard kill and a restart of the app, with no new glitches (watch for the late-app glitch from Approach 2 while the app is under load).
- A game that re-enters VR several times with Vulkan (X-Plane 12 is installed): the kneeboard returns on every entry, with no crash.
- If practical, suspend the app right after a frame is published (for example with a debugger) and confirm the game keeps running with the last frame on screen.

## Left to the builder

- Where the `FenceReady` check lives (a trait method on the backend graphics type is the obvious place) and the exact `last_good` data layout, as long as a frame is drawn from its own snapshot.
- How the harness's fake runtime blocks on a fence, and how a test-only panic hook is compiled in (a cargo feature or `cfg(test)`).
- The names and message text of the one-line disable log.
- Whether `HAVE_VULKAN_ENABLE2` needs to be per-instance or can stay process-wide because it only records what the loader reported.
- The order of the tasks (suggested: fault-injection harness first, so each fix lands with a failing test).

## Risks

- Approach 2's late-app glitch (see above). Mitigation: measure on hardware; Approach 1 is the fallback design.
- Moving the Vulkan state per-instance touches code that handles the game's own Vulkan objects; the harness Vulkan scripts and a real multi-entry run are the guard.
- Disabling after a panic hides a bug in the field unless the log line is read. The debug-stream line is the only record until Phase 2c adds richer tracing.

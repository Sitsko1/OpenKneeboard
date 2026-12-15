---
parent: Internals
---

# Rust Port Parity Contract (Phase 1: SHM and the OpenXR layer)

Phase 1 ports the SHM frame transport (`src/lib/SHM.cpp`) and the OpenXR API layer (`src/injectables/OpenXR*`) to Rust **without changing behavior**. This document defines "without changing behavior": Phase 1 is done when the Rust code meets every rule below, and the evidence comes from the harness described in "How parity is measured".

Behavior changes, including the isolation fixes the spec calls for, belong to Phase 2 and are listed at the end. Spec: `docs/superpowers/specs/2026-11-22-rust-port-plugins-passthrough-design.md`.

## Unit of parity

Parity is judged on two observable outputs. Internal structure, threading, and code layout are free to differ.

1. **SHM:** *(Superseded in Phase 2a: the v1 format is deleted and the C++ `SHM::Writer`/`SHM::Reader` are thin wrappers over the Rust v2 implementation. There is one implementation, so there is nothing to compare byte for byte. The unit of parity is now v2's own tests: the `okb-shm` v2 unit, stress, cross-process and bitness tests, and the C++ `SHMTest.*`. The rules below are the Phase 1 record; the payload layouts and the `ActiveConsumers` mapping are still pinned by `SHMLayout.MatchesManifest` and `rust/crates/okb-shm/tests/layout.rs`.)*
   - the byte layout of the shared header and frame slots (`SharedData`, `SharedData::Frame`, `Config`, `LayerConfig`, `VRRenderSettings`, `VRLayer`), and the name of the mapping and mutex.
   - the byte layout and contents of the second mapping, `ActiveConsumers` (`src/lib/include/OpenKneeboard/SHM/ActiveConsumers.hpp`), after each reader and layer action. The app reads it to pick the render resolution, to enable the global mouse hook (`AnyVR()`), and to show the elevated-consumer warning.
   - for the same sequence of writer actions (`Writer(luid)`, `lock`/`unlock`, `BeginFrame`, `SubmitFrame`, `SubmitEmptyFrame`, `Detach`, destruction), the result of each `Reader::MaybeGet()`: either the `Frame` fields (`mConfig`, `mLayers`, `mFenceIn`, `mIndex`, and whether `mTexture`/`mFence` are usable) or the `Frame::Error` value. This also covers `Reader::operator bool` and `OnSessionChanged()` calls.
2. **OpenXR layer:** for each `xrEndFrame`, the list of `XrCompositionLayerQuad` the layer appends to the game's layers:
   - count and order
   - `pose` and `size`
   - `subImage` (swapchain and image rect)
   - `layerFlags` and `eyeVisibility`
   - the `space` the quads are expressed in

## Must match exactly

- **SHM byte layout (v1; superseded by `docs/internals/shm-v2.md`):** size and field offsets of every shared structure, for both 64-bit and 32-bit builds. Today C++ asserts only the total (`static_assert(SHM_SIZE == 3024)` in `src/lib/SHM.cpp`). Phase 1 adds C++ `static_assert`s on field offsets, and Rust tests that assert the same sizes and offsets. Handles stay 64-bit wide (`FixedSizeHandle`) in both builds.
- **The constants `SHMSwapchainLength` (2) and `MaxViewCount` (16):** already enforced by `rust/crates/okb-shm/tests/matches_cpp.rs`.
- **Mapping and mutex names (v1; superseded by `docs/internals/shm-v2.md`):** `{ProjectReverseDomain}/{Major}.{Minor}.{Patch}.{Build}-s{SHM_SIZE:x}` plus `.mutex`; ActiveConsumers is `{ProjectReverseDomain}/{Major}.{Minor}.{Patch}.{Build}/ActiveConsumers-s{size:x}`.
- **ActiveConsumers writes:** every `MaybeGet()` that passes the GPU check calls `ActiveConsumers::Set(consumerKind)` before the layer-count check, so `NoLayers` and successful reads both mark the consumer active; `NoFeeder` and `IncorrectGPU` do not. The `ActiveConsumers` field layout must match byte for byte.
- **`Frame::Error` results:** the same error for the same writer actions, *including precedence*. Checks run in this order: no feeder, then GPU mismatch, then no layers, then unusable handles.
- **Swapchain index selection:** `mFrameNumber % SHMSwapchainLength` for both reader and writer. `BeginFrame` returns `(mFrameNumber + 1) % SHMSwapchainLength`.
- **Session semantics:** a new `mSessionID` on writer construction and on `Detach()`. `OnSessionChanged()` fires on the first `MaybeGet()` that sees a new session.
- **Layer count:** one quad per VR-enabled `LayerConfig`, truncated to `mMaxLayerCount - frameEndInfo->layerCount` (the runtime's `maxLayerCount` minus the game's own layers; later layers are dropped). If that leaves zero, the game's `xrEndFrame` is forwarded unchanged.
- **Layer order:** SHM order, except that the quad of the global-input layer (`Config::mGlobalInputLayerID`) is swapped with the last quad, so it is drawn topmost (`std::swap(addedXRLayers.back(), addedXRLayers.at(topMost))` in `src/injectables/OpenXRKneeboard.cpp`). Only the quads are swapped; each keeps its own `subImage`.
- **Layer flags:** `XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT`.
- **Gaze-input focus side effects:** the same `SHM::ActiveConsumers::SetActiveInGameViewID` calls (see `VRKneeboard::GetLayers`).

## Acceptable differences

- **Pose:** position within 1e-5 m and orientation within 1e-5 rad of the C++ result (compare quaternions up to sign: `|dot(a, b)| ≥ 1 − 1e-5`). Quad `size` within 1e-5 m.
- **Logging and tracing:** wording, event names, and which events are emitted (`dprint`, TraceLogging) may differ.
- **Timing:** CPU time per call may differ, but it must not regress beyond the R4 budget (0.5 ms CPU in `xrEndFrame`).
- **Rust-internal error handling:** may replace C++ exceptions, *as long as the observable result is the same* (for example, a C++ path that throws and terminates must still terminate in Phase 1; changing that is Phase 2).
- **Out-of-range layer count:** The Rust reader clamps a peer-written `mLayerCount` above `MaxViewCount` (16) to 16 when copying layers; the C++ reader reads out of bounds there. A valid writer never exceeds 16 (the C++ writer `fatal()`s first).
- **Padding bytes:** Padding bytes have no defined value. The C++ writer copies a temporary whose trailing `Frame` padding is indeterminate (0xCC in Debug builds, stack contents in Release), so the differential harness masks the trailing padding of each `SharedData::Frame` slot along with `mSessionID`. The Rust writer always writes zeros there.

## How parity is measured

Both harnesses are built in Phase 1.

- **SHM differential harness:** feeds an identical script of writer actions to the C++ and the Rust writers (in-process, through `okb-ffi`) and reads back with both readers in all four writer/reader combinations. It compares every `MaybeGet()` result field by field, compares the bytes of the frame SHM after each step, and, for each consumer kind, which `ActiveConsumers` timestamp field a passing read sets (the timestamps themselves differ from run to run). The scripts start with the scenarios in `src/tests/SHM_test.cpp` and add multi-layer frames, swapchain wrap-around, and detach and reattach. The byte comparison masks `mSessionID`, which is random per writer and per detach, and the trailing padding of each frame slot (see "Acceptable differences"); every other byte must match. Implemented as `SHMParity.*` in `src/tests/SHMParity_test.cpp` for wire format v1; removed in Phase 2a, when the v1 format was deleted (one implementation remains, so the v2 tests above replace it).
- **Layer recorded-frame comparison:** implemented as `RustLayerParity.*` in `src/tests/OpenXRLayerParity_test.cpp`. A fake OpenXR runtime and a D3D11 feeder publish a fixed set of layers (including more layers than the runtime allows, and a global-input layer that is not last in SHM order), once through the C++ layer and once through the Rust layer. Every script runs for a D3D11, a D3D12 and a Vulkan session (`Apis/RustLayerParity.*/D3D11`, `/D3D12` and `/Vulkan`). The harness records the appended quads per `xrEndFrame`; Phase 1 passes when every recorded frame matches under the rules above. It also compares the swapchain pixels within ±1 per 8-bit channel against the C++ layer on the same graphics API. D3D11 and D3D12 both run on WARP in CI. Vulkan needs a hardware GPU that can import the D3D11 texture and fence, so the `/Vulkan` cases run only on local hardware with `OKB_REQUIRE_VULKAN_HARNESS=1`; CI skips them. That is a known gap in the CI gate. The C++/Rust layer switch (the `OpenXRLayer` app setting) is only needed for the manual hardware check in `rust-openxr-layer.md`.
- **Unit tests:** the C++ characterization tests in `src/tests/` (`VRKneeboard_test.cpp`, `RayIntersectsRect_test.cpp`, `SHM_test.cpp`) are mirrored in Rust with the same inputs and expected values.

## Phase 1d scope

The Rust layer supports D3D11, D3D12 and Vulkan sessions. Vulkan needs `XR_KHR_vulkan_enable2`; without it, as in C++, there is no kneeboard and the frame is forwarded unchanged.

## Known quirks (preserve in Phase 1)

Characterization tests found these behaviors. They may look wrong, but Phase 1 keeps them; fixing any of them is a separate, later change.

- `SemVer.ToSemVerStringCharacterization`: `ToSemVerString("1.2.3.4")` returns `"1.2.3.4"` unchanged, which is not valid SemVer. `CompareSemVer()` then logs a warning and returns `Equal` for any version it cannot parse.
- `RayIntersectsRect.RespectsRectRotation`: a ray along the center line of an edge-on rect (yawed 90°) reports a hit. Float error tilts the plane slightly, so the ray meets it at exactly the rect center. This feeds gaze detection (`VRKneeboard::IsLookingAtKneeboard`).
- `SHMTest.EmptyFrameCharacterization`: `Writer::SubmitEmptyFrame()` never sets `FEEDER_ATTACHED`, so readers see `NoFeeder` (not `NoLayers`) from a writer that has only submitted empty frames.
- `SHMTest.GpuMismatchCharacterization`: the GPU check comes before the layer-count check. A reader on the wrong GPU gets `IncorrectGPU` even for a zero-layer frame, while a reader on the right GPU gets `NoLayers`. A wrong-GPU reader also skips `ActiveConsumers::Set`.
- `VRKneeboard.FirstFrameDoesNotRecenter`: no recenter happens until `mRecenterCount` changes from 0. Before the first recenter, kneeboards are placed relative to the tracking-space origin, with eye height taken from the first headset pose ever seen.
- `SHM::Writer` (observed in code): constructing a writer unconditionally resets the whole shared header, even if another writer is live.
- `ActiveConsumers::Set(OpenXR_D3D12)` sets `mOpenXR_D3D11`, not `mOpenXR_D3D12`, so D3D12 consumers are reported as D3D11 and `mOpenXR_D3D12` is never set. Pinned by Rust test `d3d12_consumer_sets_d3d11_timestamp_quirk` and, until Phase 2a, by `SHMParity.ActiveConsumers`.
- OpenXR layer HMD pose cache: it is process-static and keyed on `displayTime`. A `displayTime` of 0 returns the default pose without locating.
- OpenXR layer, Vulkan device creation: `timelineSemaphore` (and the sprite batch's descriptor-indexing and dynamic-rendering features) are set to `VK_TRUE` in place in the game's own feature structs when the chain has them; a struct is prepended only when none is present.
- OpenXR layer, Vulkan sprite batch: one vertex buffer, one uniform buffer and one descriptor set are rewritten on every `End()`, even while an earlier frame's commands may still be executing. Sources are de-duplicated by image view, and each source's clamp rect comes from the first sprite using it, so every layer is clamped to the first layer's source rect. An empty `End()` returns without recording (D3D11 and D3D12 terminate instead).
- OpenXR layer, Vulkan: no layout transitions. The imported SHM image is created `UNDEFINED` and sampled as `SHADER_READ_ONLY_OPTIMAL`; the swapchain image is assumed to be `COLOR_ATTACHMENT_OPTIMAL`. The SHM image size is the frame's `Config::mTextureSize`, not queried from the handle.

## Fixed in Phase 2b (Rust layer only)

The C++ layer is unchanged and keeps the old behavior of each item below. The Rust layer now does this (spec: `docs/superpowers/specs/2026-12-12-phase2b-layer-hardening-design.md`):

- **No GPU wait on the app's fence or semaphore (R1):** on D3D11, D3D12 and Vulkan the layer CPU-polls the fence (`completed >= fence_in`; a negative value is never ready) and never queues a wait in the game's queue. When the newest frame is not ready, it redraws the last completed frame (`last_good`) if its texture and fence handles are still valid, and otherwise forwards the game's call unmodified. A hard-killed app therefore freezes the kneeboard on its last frame; it never stalls the game.
- **A panic or poisoned lock disables the layer (R2):** the process-wide `DISABLED` flag is set (cleared by the next `xrCreateApiLayerInstance`), one debug-stream line `disabled: <reason>` is logged, and the game's call is forwarded unmodified exactly once. The release profile stays `panic=unwind`. After a panic in `xrEndFrame` the kneeboard is leaked, not dropped, and `Drop` impls skip their GPU waits while unwinding (no double-panic abort).
- **Unknown runtime state forwards unmodified and disables the layer (R5):** this covers the items below.
- **Vulkan state is per OpenXR instance (G5):** it is reset at `xrCreateApiLayerInstance`, so a game that destroys its OpenXR instance and creates another on each VR entry keeps the kneeboard (`vulkan_instance_after_destroy_works`). An overlapping second Vulkan instance (created before the first is destroyed) is forwarded unmodified and the first keeps working (`overlapping_vulkan_instance_forwards_unmodified`).
- **Forward unmodified and disable the layer, instead of terminating:**
  - a Vulkan device created before the instance (`device_before_instance_forwards_and_disables`) or a second Vulkan device (`second_vulkan_device_forwards_and_disables`);
  - a second Vulkan swapchain, or releasing an inactive one (`second_swapchain_forwards_and_disables`, `release_inactive_swapchain_forwards_and_disables`);
  - an unavailable `VK_FORMAT_B8G8R8A8_SRGB`, including a format-enumeration failure (`missing_srgb_format_forwards_and_disables`; the C++ layer still asks for BGRA anyway, as `RustLayerParity.FormatFallback/Vulkan` records);
  - a sprite atlas index past its cached atlas (`atlas_overrun_forwards_and_disables`);
  - failed swapchain creation, acquire, wait or release calls. Only creation and acquire failures are pinned by tests (`failed_swapchain_creation_forwards_and_disables`, `failed_swapchain_acquire_forwards_and_disables`); the wait and release failure paths share the same code path but are untested.

Known limits: `DISABLED` is process-wide, so two simultaneous OpenXR instances in one process share it. With overlapping Vulkan instances, a device or session built on the unmodified second `VkInstance` is still merged and hooked using the first instance's recorded state. A game that keeps its `XrInstance` but creates a new `VkInstance` or `VkDevice` on each VR entry has the layer disabled by the device hook for the rest of the process (no crash); per-instance Vulkan state only helps a game that creates a new `XrInstance` per entry.

### Still panics (guard-caught, not converted)

These still panic in the Rust layer. The R2 guard catches them, so the visible outcome is forward-and-disable, but the kneeboard is leaked and the logged reason is a panic message rather than a deliberate one:

- game layers above the runtime's maximum (`compose.rs`);
- `SpriteAtlas::new` "Can not fit";
- the `Kneeboard::new` checks;
- a `DuplicateHandle` failure;
- the other `expect`s inside the kneeboard's GPU work.

## Changed in Phase 2c (Rust layer only)

The C++ layer is unchanged: it ignores `heartbeat_ns` and has no time budget. The Rust layer now does this (spec: `docs/superpowers/specs/2026-12-14-phase2c-watchdog-budget-design.md`):

- **Heartbeat watchdog (R3):** the app stamps `heartbeat_ns` on every frame-timer tick. The kneeboard hides after more than 2 s without a heartbeat and returns on the first frame after the heartbeat resumes. A heartbeat of 0, or one in the future, is never stale. While stale the layer forwards the game's frame unmodified. It is not a disable: nothing is torn down and `DISABLED` is not set. The debug stream (prefix `OpenKneeboard-OpenXR-Rust: `) gets one `heartbeat stale: hiding the kneeboard` line when it goes stale and one `heartbeat resumed` line when it resumes.
- **Frame budget (R4):** the layer times its own `xrEndFrame` work. It logs `over frame budget: 10 frames over 500000 ns, last <n> ns` (at most once per kneeboard instance) and sets an `over_budget()` flag after 10 consecutive frames over 0.5 ms. Nothing acts on the flag until Phase 4. The measurement runs from the start of the layer's `xrEndFrame` hook to just before its final call to the runtime's `xrEndFrame`. It includes the runtime's swapchain-image acquire and wait (cost the layer's work imposes on the game thread) and excludes the runtime's own `xrEndFrame`. Phase 4 must account for the acquire and wait when it acts on the flag. Only frames where the layer drew count; early forwards neither count nor reset the run.

## Changes deferred to later phases

- **The C++ layer is unchanged:** its unbounded fence waits, `fatal()` and assert crashes, and the Vulkan quirks fixed above for the Rust layer (process-wide state, a second instance or device terminating, an atlas overrun, no format negotiation) all still apply to it.

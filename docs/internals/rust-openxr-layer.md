---
title: Rust OpenXR layer
parent: Internals
---

# Rust OpenXR layer (Phase 1d)

OpenKneeboard ships two OpenXR API layers: the C++ layer (the default) and a Rust port. They are behavior-identical by design; see [the parity contract](rust-port-parity-contract.md). Only one is registered and enabled per bitness at a time.

## Scope

The Rust layer supports **D3D11, D3D12 and Vulkan** (`XR_KHR_vulkan_enable2` only). A Vulkan game must use `XR_KHR_vulkan_enable2` and create its Vulkan instance and device through `xrCreateVulkanInstanceKHR` and `xrCreateVulkanDeviceKHR`; otherwise it gets no kneeboard (with either layer).

> **Warning:** with the **C++ layer**, a Vulkan game that creates a second OpenXR Vulkan instance (or device) while the layer is loaded terminates. The Rust layer (Phase 2b) resets its Vulkan state per OpenXR instance, so VR re-entry works; it forwards an unexpected second device or an overlapping second instance unmodified instead of terminating. See [the parity contract](rust-port-parity-contract.md).

## Selecting the Rust layer

1. Close OpenKneeboard.
2. In `%LOCALAPPDATA%\OpenKneeboard\Settings\App.json`, add `"OpenXRLayer": "Rust"` (valid values are `"Cpp"` and `"Rust"`; a missing or unknown value means `Cpp`).
3. Start OpenKneeboard, open the VR settings page, and turn OpenXR off, then on again, for 64-bit (and 32-bit if needed). Accept the administrator prompt each time.

Enabling one implementation disables the other (and any stale registrations of the same JSON); turning OpenXR off disables both. To go back, set `"OpenXRLayer": "Cpp"` (or remove the field) and toggle OpenXR off and on again.

An install or upgrade re-registers the C++ layer for both bitnesses and disables the Rust layer, so re-select Rust afterward (toggle OpenXR off, then on, as in step 3).

## Manual hardware checklist

Run on a machine with a Quest 3 and Virtual Desktop (VDXR is the active OpenXR runtime). Run the whole list once with the C++ layer, then again with the Rust layer, and compare. Tick a box only if the stated observation is true.

Setup:

- [ ] VR settings shows OpenXR enabled for 64-bit, and `regedit` under `HKLM\SOFTWARE\Khronos\OpenXR\1\ApiLayers\Implicit` shows exactly one OpenKneeboard JSON with value `0`: `OpenKneeboard-OpenXR.json` (C++ run) or `OpenKneeboard-OpenXR-Rust.json` (Rust run); the other has value `1` or is absent.

`hello_xr -g D3D11` on VDXR:

- [ ] hello_xr starts and renders in the headset with no error dialog and no crash.
- [ ] The kneeboard is visible, at the same position and the same size as in the C++ run.
- [ ] Looking at the kneeboard makes it zoom (gaze zoom); looking away returns it to normal size.
- [ ] Recentering (the OpenKneeboard recenter action) moves the kneeboard in front of you.
- [ ] With a second view set as the global input layer, both views appear, and the global-input view is in the same place as in the C++ run.
- [ ] Closing OpenKneeboard mid-session makes the kneeboard disappear while hello_xr keeps running with no crash. Restarting OpenKneeboard brings it back.
- [ ] Exiting hello_xr leaves no crash report or orphaned process.

One 64-bit D3D11 game:

- [ ] The game launches in VR, the kneeboard is visible and usable (page turns, gaze zoom), and the game does not crash during 10 minutes of play.

`hello_xr -g D3D12` on VDXR: repeat every `hello_xr` item above.

One 64-bit D3D12 game (for example MSFS 2020 or 2024 in DX12 mode):

- [ ] The game launches in VR, the kneeboard is visible and usable (page turns, gaze zoom), and the game does not crash during 10 minutes of play.

`hello_xr -g Vulkan2` on VDXR (use the Vulkan build in `%LOCALAPPDATA%\okb-hwtest\build-vk`): repeat every `hello_xr` item above. With more than one kneeboard layer, every layer is clamped to the first layer's source rectangle on Vulkan; this is a kept C++ quirk, not a Rust bug.

One 64-bit Vulkan OpenXR game (for example X-Plane 12):

- [ ] The game launches in VR, the kneeboard is visible and usable (page turns, gaze zoom), and the game does not crash during 10 minutes of play, with each layer.
- [ ] Entering and leaving VR several times in one game process terminates the game with the **C++** layer (the second-instance quirk above). Record it; do not treat it as a failure. With the Rust layer see the Phase 2b checklist.

For the comparison, capture `OutputDebugString` for both layers (the C++ layer needs `HKCU\SOFTWARE\Fred Emmott\OpenKneeboard\AlwaysWriteToDebugStream = 1`, DWORD, in Release builds) and compare `xrEndFrame` failures per session.

Result:

- [ ] Every Rust-run observation matches the C++ run. Record any difference, with a screenshot, before ticking.

## Phase 2a checklist: SHM v2

Phase 2a replaced the mutex-based SHM frame transport with the lock-free v2 format ([shm-v2.md](shm-v2.md)), implemented once in Rust (`okb-shm`). The app writes it, and every consumer reads it: the C++ OpenXR layer, the SteamVR overlay and the viewer tools through `okb-ffi`, and the Rust OpenXR layer directly. The v1 format is deleted.

What a tester should see: the kneeboard behaves exactly as before, with both layers, on all three APIs. Closing the app makes the kneeboard disappear. Killing it hard leaves the C++ layer's kneeboard frozen on its last frame (nothing clears the feeder flag, and the C++ layer ignores `heartbeat_ns`); the Rust layer hides it after about 2 s (Phase 2c). In both cases the game keeps running (before, a hung app could hang the game). Restarting the app brings it back.

Setup: the app and both layers must come from the same dev build (all v2). An older installed OpenKneeboard release uses v1, which has a different mapping name, so a mismatched pair (old app with new layer, or new app with old layer) shows no kneeboard. It must not crash.

`hello_xr` builds: D3D11 and D3D12 in `%LOCALAPPDATA%\okb-hwtest\build`, Vulkan in `%LOCALAPPDATA%\okb-hwtest\build-vk`. Run each block once with the C++ layer and once with the Rust layer.

For each of `hello_xr -g D3D11`, `-g D3D12` and `-g Vulkan2`:

- [x] hello_xr starts and renders in the headset with no crash, and the kneeboard is visible, with the same position and size as before Phase 2a.
- [x] Page turns and gaze zoom work.
- [x] Closing OpenKneeboard gracefully (exit from the app) makes the kneeboard disappear while hello_xr keeps running, with no hang.
- [x] Killing OpenKneeboard hard (Task Manager, end task): hello_xr keeps running with no hang, and the kneeboard freezes on its last frame (Phase 2c's watchdog later made the Rust layer hide it).
- [x] Restarting OpenKneeboard brings the kneeboard back without restarting hello_xr.

Other readers (if available):

- [ ] SteamVR overlay (needs SteamVR): the kneeboard shows in SteamVR, and it disappears when the app is closed gracefully, freezes on its last frame when the app is killed, and returns live when the app is restarted.
- [x] `viewer-d3d11` shows the current kneeboard frame.

Mismatched versions (an older installed release next to the dev build):

- [ ] Old app with the new layer: no kneeboard, no crash in the game.
- [x] New app with the old layer: no kneeboard, no crash in the game.

## Phase 2b checklist: layer hardening (Rust layer only)

Phase 2b changed the Rust layer only. It never queues a GPU wait on the app's fence or semaphore: it CPU-polls, and when the newest frame is not ready it redraws the last completed frame (or forwards the game's call unmodified). A panic, a poisoned lock or an unexpected runtime state forwards the game's call unmodified and disables the layer for the rest of that OpenXR instance. Vulkan state is per OpenXR instance, so VR re-entry works. A hard-killed app never stalls the game (Phase 2c later added a watchdog that hides the kneeboard after about 2 s). Use the same dev build and `hello_xr` builds as for Phase 2a, with the Rust layer enabled.

For each of `hello_xr -g D3D11`, `-g D3D12` and `-g Vulkan2`, behaving as in the Phase 2a results table:

- [ ] hello_xr starts and renders in the headset with no crash, and the kneeboard is visible, with the same position and size as before Phase 2b.
- [ ] Page turns and gaze zoom work.
- [ ] Closing OpenKneeboard gracefully makes the kneeboard disappear while hello_xr keeps running, with no hang.
- [ ] Killing OpenKneeboard hard (Task Manager, end task): hello_xr keeps running with no hang, and gaze zoom still works (with the Phase 2c watchdog, the kneeboard then hides after about 2 s; see the Phase 2c block).
- [ ] Restarting OpenKneeboard brings the kneeboard back without restarting hello_xr.
- [ ] Under load (for example, a busy GPU or a fast page-turn loop), the kneeboard shows no glitch from a late app frame (a flash, a wrong page, or a stale frame that does not catch up).
- [ ] Capture the debug stream (`OutputDebugString`, for example with DebugView) for every run. A pass needs no `disabled:` line and no unexplained fence-failure line (an open, import or counter-query failure for the app's fence, logged once per frame index and handle).
- [ ] With the app otherwise idle, turn one page and confirm the kneeboard updates promptly, not one change behind, on D3D11, D3D12 and Vulkan2. The test harness feeder CPU-blocks after Flush, but the real app only queues Signal without Flush, so a late fence shows as the previous frame lingering. The fake runtime cannot check this.
- [ ] In the Vulkan2 run, confirm the runtime lists `VK_FORMAT_B8G8R8A8_SRGB`: the layer's pre-check disables the layer otherwise, so a `disabled:` line naming the format means the runtime lacks it.

One 64-bit Vulkan OpenXR game (X-Plane 12 is installed):

- [ ] Enter and leave VR several times in one game process: the kneeboard returns on every entry, and the game does not crash.
- [ ] For each VR entry, record whether the log shows a new `xrCreateApiLayerInstance`. Per-instance Vulkan state only helps a game that creates a new `XrInstance` per entry. A game that keeps its `XrInstance` and creates a new `VkInstance` or `VkDevice` per entry has the layer disabled by the device hook for the rest of the process (no crash). A follow-up (reset to the first-instance state when no kneeboard is live) is only to be built if hardware shows that pattern.

Optional:

- [ ] Suspend OpenKneeboard right after it publishes a frame (for example, with a debugger or Process Explorer): the game keeps running; the last frame stays on screen for up to about 2 s, then the Phase 2c watchdog hides it.

## Phase 2c checklist: heartbeat watchdog and frame budget (Rust layer only)

Phase 2c changed the Rust layer and the app's frame timer. The app stamps `heartbeat_ns` on every frame-timer tick. The Rust layer hides the kneeboard while the heartbeat is more than 2 s stale (it forwards the game's frame unmodified, and does not disable itself) and shows it again on the first frame after the heartbeat resumes. The layer also times its own `xrEndFrame` work and logs, and flags, 10 consecutive frames over 0.5 ms; nothing acts on the flag yet. The C++ layer, the SteamVR overlay and the viewer all ignore the heartbeat, so with the overlay running a hard-killed app still leaves a frozen kneeboard there. Use the same dev build and `hello_xr` builds as for Phase 2a, with the Rust layer enabled.

For each of `hello_xr -g D3D11`, `-g D3D12` and `-g Vulkan2`, with the debug stream captured (`OutputDebugString`, for example with DebugView) for every run:

- [ ] Hard-kill the app: the kneeboard disappears within about 2 to 3 seconds and `hello_xr` keeps running.
- [ ] Restart the app: the kneeboard returns without restarting `hello_xr`.
- [ ] Leave the app idle with no input for 1 minute: the kneeboard stays.
- [ ] Suspend the app: the kneeboard disappears. Resume it: the kneeboard returns.
- [ ] Open a large PDF and switch profiles: the kneeboard does not blink out.
- [ ] The debug stream shows one `heartbeat stale: hiding the kneeboard` and one `heartbeat resumed` line per episode. Record any `over frame budget: 10 frames over 500000 ns, last <n> ns` line and its numbers.

## Results

### Phase 2b: layer hardening (Rust layer)

Pending: hardware run.

### 2026-12-12: Phase 2a, code at commit `43ac268c` (RelWithDebInfo)

Environment: Quest 3, Virtual Desktop (VDXR active runtime), `hello_xr` from OpenXR-SDK-Source `release-1.1.65`. The app and both layers came from one dev build (`build-tests`, all v2). Exactly one OpenKneeboard layer was enabled for each run, and the loaded DLL path was checked in each `hello_xr` process. The "kill" rows used a hard process kill of `OpenKneeboardApp.exe`; "close" used a normal window close.

| API | Layer | Visible, same position and size | Gaze zoom | Page turns | Close: kneeboard disappears, no hang | Kill: freezes, no hang, zoom works | Restart: returns live, no `hello_xr` restart |
|---|---|---|---|---|---|---|---|
| D3D11 | C++ | Pass | Pass | Pass | Pass | Pass | Pass |
| D3D11 | Rust | Pass | Pass | Pass | Pass | Pass | Pass |
| D3D12 | C++ | Pass | Pass | Pass | Pass | Pass | Pass |
| D3D12 | Rust | Pass | Pass | Pass | Pass | Pass | Pass |
| Vulkan2 | C++ | Pass | Pass | Not verified | Pass | Pass | Pass |
| Vulkan2 | Rust | Pass | Pass | Not verified | Pass | Pass | Pass |

Page turns on Vulkan2 were not verified: all the kneeboards on that profile were pass-through. Page turns do work through the same v2 path in the D3D11 and D3D12 runs and in the viewer.

Other readers and version mismatch:

| Check | Result |
|---|---|
| `OpenKneeboard-Viewer.exe` (kneeboard 5, Quick Start tab) shows the current frame and follows page turns | Pass |
| SteamVR overlay | Not run (skipped by the owner) |
| Old installed release (1.12.14) app with the new layer | Not run: the 1.12.14 app crashed at startup (`0xc0000409`, before `hello_xr` was launched). Likely cause, not confirmed: it rejects settings the 1.13 dev build already migrated |
| New app with the old installed layer (1.12.14) | Pass: the scene rendered, no crash, no kneeboard |

Notes:
- `hello_xr -g Vulkan2` reports `Responding = false` to Windows from launch, with or without OpenKneeboard running. It is a property of its Vulkan window, not of closing the app. The scene kept animating, so Vulkan results rely on the headset view.
- No OpenKneeboard or `hello_xr` crash events (WER) during the run. The one crash was the old installed app above; the one other WER entry was a leak report for SteamVR's `steamtours.exe`.

Result: every v2 observation matched between the C++ and Rust layers.

### 2026-12-02: Phase 1d, commit `c7162fcd` (RelWithDebInfo)

Environment: as for Phase 1c. `hello_xr` from OpenXR-SDK-Source `release-1.1.65`, rebuilt with the Vulkan SDK 1.4.363 (`-g Vulkan2`, so `XR_KHR_vulkan_enable2`). `OutputDebugString` was captured for both layers, as for Phase 1c.

`hello_xr -g Vulkan2`:

| Check | C++ | Rust |
|---|---|---|
| Exactly one OpenKneeboard JSON enabled | Pass | Pass |
| Renders, no error | Pass | Pass |
| Kneeboard visible, same position and size | Pass | Pass (matches C++) |
| Gaze zoom | Pass | Pass |
| Recenter moves only the kneeboard | Pass | Pass |
| App closed mid-session: kneeboard disappears, hello_xr keeps running; returns on restart | Pass | Pass |
| hello_xr exits cleanly; no crash dump or WER event | Pass | Pass |
| `xrEndFrame` failures (1 session each) | 0 | 0 |

Both layers created the same 2215x4050 swapchain in `VK_FORMAT_B8G8R8A8_SRGB`. `hello_xr`'s Vulkan renderer does not grow its memory (unlike its D3D12 renderer).

Not run yet: a 64-bit Vulkan OpenXR game (X-Plane 12 is installed for this), including several VR entries and exits in one process; the global-input-layer item, as for Phase 1b.

Result: every Rust observation matched the C++ run.

### 2026-11-29 to 2026-11-30: Phase 1c, commits `82eeec30` and `7ae2a1d5` (RelWithDebInfo)

Environment: as for Phase 1b, plus MSFS 2020 1.39.12 (Microsoft Store) with `PreferD3D12 1`. Layers were switched and the loaded DLLs confirmed as for Phase 1b. For MSFS, `OutputDebugString` was captured for both layers; the C++ layer needs `HKCU\SOFTWARE\Fred Emmott\OpenKneeboard\AlwaysWriteToDebugStream = 1` in Release builds.

`hello_xr -g D3D12` (commit `82eeec30`):

| Check | C++ | Rust |
|---|---|---|
| Exactly one OpenKneeboard JSON enabled | Pass | Pass |
| `hello_xr -g D3D12` renders, no error | Pass | Pass |
| Kneeboard visible, same position and size | Pass | Pass (matches C++) |
| Gaze zoom | Pass | Pass |
| Recenter moves only the kneeboard | Pass | Pass |
| App closed mid-session: kneeboard disappears, hello_xr keeps running; returns on restart | Pass | Pass |
| hello_xr exits cleanly; no crash dump or WER event | Pass | Pass |

`hello_xr`'s own D3D12 renderer grows its private memory by about 29 MB/s on this machine with no API layer loaded; neither layer adds to that rate.

MSFS 2020, D3D12, entering and leaving VR repeatedly (each VR entry is a new OpenXR session):

| Build | Sessions | `xrEndFrame` failures | Freezes or crashes | Swapchain creation |
|---|---|---|---|---|
| C++ layer | 12 logged, plus one unlogged 10-minute flight | 0 | 0 | about 3 ms |
| Rust, `82eeec30` (5 of these sessions with temporary diagnostic logging) | 10 | 3 (`ERROR_HANDLE_INVALID`, within about 12 s of session start) | 2 (a VD `xrEndFrame` hang about 7.5 minutes in; a freeze about 47 s in, then MSFS exited) | 100-155 ms, inside VD's `xrEnumerateSwapchainImages` |
| Rust, `7ae2a1d5` | 6 | 0 | 0 | about 4.5 ms |

The failures came from the Rust SHM clients dropping their cached shared resources (on D3D12, waiting for the game's queue to idle) on the first `map` after a session change, while a runtime swapchain image was acquired but not released. C++ does this inside `MaybeGet`, before acquiring the image. `7ae2a1d5` moves the drop to right after `maybe_get` (`Graphics::on_shm_read`). The harness cannot show this, because the fake runtime does not wait on the game's queue when handing out swapchain images.

Not run: a single continuous 10-minute MSFS flight on `7ae2a1d5` (the six sessions above add up to several minutes of VR); the global-input-layer item, as for Phase 1b.

Result: on `7ae2a1d5`, every Rust observation matched the C++ run.

### 2026-11-28: Phase 1b, commit `b896c4c9` (RelWithDebInfo)

Environment: Quest 3, Virtual Desktop 1.34.25 (VDXR active runtime), `hello_xr` from OpenXR-SDK-Source `release-1.1.65`, DCS World 2.9.32.30490. Layers were switched with `OpenKneeboard-OpenXR-Helper.exe enable-HKLM-64` / `enable-HKLM-64-rust` (the commands the VR settings toggle runs), and the loaded DLL was confirmed in each process's module list.

| Check | C++ | Rust |
|---|---|---|
| Exactly one OpenKneeboard JSON enabled | Pass | Pass |
| `hello_xr -g D3D11` renders, no error | Pass | Pass |
| Kneeboard visible, same position and size | Pass | Pass (matches C++) |
| Gaze zoom | Pass | Pass |
| Recenter (`OpenKneeboard-RemoteControl-RECENTER_VR.exe`) moves only the kneeboard | Pass | Pass |
| App closed mid-session: kneeboard disappears, hello_xr keeps running; returns on restart | Pass | Pass |
| hello_xr exits cleanly; no crash dump or WER event | Pass | Pass |
| DCS (64-bit D3D11): kneeboard visible and usable, 10+ minutes, no crash | Not run | Pass |

Not run: the global-input-layer item (no second view was configured); `RustLayerParity` covers that layer order on WARP. Windows marked DCS as not responding twice in the first two minutes of loading; no stutter was seen in play.

Result: every Rust observation matched the C++ run.

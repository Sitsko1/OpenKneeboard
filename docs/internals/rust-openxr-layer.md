---
title: Rust OpenXR layer
parent: Internals
---

# Rust OpenXR layer (Phase 1c)

OpenKneeboard ships two OpenXR API layers: the C++ layer (the default) and a Rust port. They are behavior-identical by design; see [the parity contract](rust-port-parity-contract.md). Only one is registered and enabled per bitness at a time.

## Scope

The Rust layer supports **D3D11 and D3D12**. Vulkan sessions pass through with no kneeboard until Phase 1d, so use the C++ layer for Vulkan games.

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

Result:

- [ ] Every Rust-run observation matches the C++ run. Record any difference, with a screenshot, before ticking.

## Results

The Phase 1c (D3D12) hardware run is pending; the owner runs it.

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

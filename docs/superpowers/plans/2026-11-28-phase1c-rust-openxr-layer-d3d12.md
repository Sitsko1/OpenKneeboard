# Phase 1c: Rust OpenXR Layer, D3D12 (Matching Behavior) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The Rust OpenXR layer (`okb-xr-layer`) appends the same quads and draws the same pixels as the C++ layer for D3D12 games, as it already does for D3D11.

**Architecture:**
- **Split the session kneeboard.** `kneeboard.rs` today is C++ `OpenXRKneeboard` and `OpenXRD3D11Kneeboard` fused. It becomes a generic `Kneeboard<G: Graphics>` (the frame logic, unchanged), with a `Graphics` trait that mirrors the C++ virtuals (`GetSHM`, `CreateSwapchain`, `ReleaseSwapchainResources`, `RenderLayers`). D3D11 becomes the first implementation, as a pure refactor.
- **A new D3D12 boundary (`d3d12/`)** ports `SHM::D3D12::Reader`, `D3D12::SpriteBatch`, `D3D12::Renderer` and `OpenXRD3D12Kneeboard`. A small upload ring replaces DirectXTK12's `GraphicsMemory`.
- **`xrCreateSession`** picks D3D11, then D3D12, in the C++ order. Vulkan still passes through; it comes in Phase 1d.
- **Proof of parity:** the C++ layer harness gains a D3D12 fake runtime (the feeder stays D3D11, as in the real app). Every `RustLayerParity` script runs for both APIs.

**Tech Stack:**
- Rust 1.99.1, `windows` 0.62 (adds the `Direct3D12` and `System_Threading` features), `openxr-sys` 0.11.
- `dxc` for the DXIL sprite-batch shaders: vcpkg's `directx-dxc` through CMake, or the Windows SDK's `dxc.exe` for standalone cargo.
- Corrosion 0.6.1, CMake + MSVC v143, GoogleTest.

**Spec:** `docs/superpowers/specs/2026-11-22-rust-port-plugins-passthrough-design.md` (4.1, 5 Phase 1, 6).
- **Definition of done:** `docs/internals/rust-port-parity-contract.md` ("OpenXR layer", "Layer recorded-frame comparison").
- **Conventions:** this plan reuses everything the Phase 1b plan set, so read `docs/superpowers/plans/2026-11-22-phase1b-rust-openxr-layer-d3d11.md` first. Its Global Constraints apply here unchanged unless a line below overrides them.

## Global Constraints

- **No behavior changes, quirks included** (spec 5). Where C++ terminates (`fatal()`, a throwing `check_hresult`, `OPENKNEEBOARD_ALWAYS_ASSERT`, `.at()`), Rust panics, and the entry-point `guard` aborts. Quirks this plan keeps on purpose:
  - **PSO format:** the sprite-batch PSO's `RTVFormats[0]` is always `DXGI_FORMAT_B8G8R8A8_UNORM` (the `Renderer` constructor's `destFormat`), even when the swapchain falls back to an `R8G8B8A8` RTV.
  - **No barriers:** the renderer issues no resource barriers. It relies on the OpenXR rule that acquired D3D12 color images are in `D3D12_RESOURCE_STATE_RENDER_TARGET`.
  - **Rasterizer:** `{SOLID, CULL_BACK}` with every other field zero, so `DepthClipEnable = FALSE`. Depth-stencil is all zero, so depth is disabled.
  - **Image fence:** `RenderLayers` asserts, rather than waits, that the image's previous fence value has completed.
- **Not ported (no observable effect):** the `SHM::D3D12::Reader` shader-visible SRV heap and the renderer's first `SetDescriptorHeaps(frame.mShaderResourceViewHeap)`. The sprite batch immediately replaces that heap with its own SRVs. Mark the omission with a `ponytail:` comment in `d3d12/renderer.rs`.
- **Parity bar** (the same as 1b): quads per the parity contract (pose and size within 1e-5). Swapchain pixels must be within ±1 per 8-bit channel of the C++ layer **on the same graphics API**.
- **`unsafe`** only in `lib.rs`, `next.rs`, `kneeboard.rs`, `swapchain.rs`, `d3d11/*` and `d3d12/*`, each block with `// SAFETY:`. `graphics.rs`, `compose.rs` and `okb-vr` are `#![forbid(unsafe_code)]`.
- **Dependencies:** no new crates. `windows` gains `Win32_Graphics_Direct3D12`, `Win32_System_Threading` and `Win32_Security`.
- **Shaders:** compile `src/shaders/SpriteBatch.hlsl` exactly as `src/shaders/CMakeLists.txt` does for the DXIL targets: `-T vs_5_1 -E SpriteVertexShader` and `-T ps_5_1 -E SpritePixelShader`, release flags (no `-O0`/`-Zi`). `dxc` comes from `OKB_DXC` (CMake passes `DIRECTX_DXC_TOOL`), else the newest Windows 10 SDK `bin\<ver>\x64\dxc.exe`.
- **Both bitnesses:** the D3D12 code builds for `x86_64` and `i686`. The harness and parity tests run 64-bit only, as in 1b.
- `cargo clippy --all-targets` and `cargo fmt --check` are clean. US English in docs and comments.

## Review Focus

1. **Atlas resize in a D3D12 game** (a layer is added, a texture is resized). Each old swapchain image's command allocator, list and fence must outlive its in-flight GPU work. C++ waits up to 5 s per image, then aborts. Releasing early is a GPU use-after-free (device removed). Pinned by the D3D12 `AtlasResize` parity script, plus the harness's `GetDeviceRemovedReason() == S_OK` check at `xrDestroySession` (Task 5).
2. **Session ends right after a frame** (the game quits, or the app restarts its SHM session). The SHM client must wait for the game's queue to go idle before dropping the shared texture and fence, as C++ `DropResources` does. Pinned by `session_change_waits_for_queue_then_drops_cache` (Task 3) and the same device-removed check.
3. **Feeder fence not yet signaled when the layer renders.** The wait must be a GPU-side `ID3D12CommandQueue::Wait`; a CPU wait would block the game thread. Pinned by `render_waits_on_gpu_for_feeder_fence` (Task 3).
4. **More frames than upload slots.** The per-frame constant and vertex data must not be overwritten while the GPU still reads it. Pinned by `upload_ring_survives_more_frames_than_slots` (Task 2).
5. **Runtime offers only `R8G8B8A8` formats.** The C++ PSO-format quirk must be kept, so both layers produce the same pixels. Pinned by the D3D12 `FormatFallback` parity script (Task 6).

---

### Task 1: Split the kneeboard into frame logic and a `Graphics` trait (D3D11 only, pure refactor)

**Files:**
- Create: `rust/crates/okb-xr-layer/src/graphics.rs`, `src/swapchain.rs`, `src/d3d11/graphics.rs`
- Modify: `src/kneeboard.rs`, `src/lib.rs`, `src/d3d11/mod.rs`
- Test: the existing in-crate tests and the C++ `RustLayerParity.*` suite, unchanged

**Interfaces:**
- Produces:
  ```rust
  // graphics.rs (#![forbid(unsafe_code)])
  pub(crate) trait Graphics {
      /// C++ `GetSHM()`; `None` where the reader could not be opened.
      fn shm_reader(&mut self) -> Option<&mut okb_shm::Reader<Box<dyn FnMut()>>>;
      /// C++ `CreateSwapchain`; `None` is C++ `nullptr`. Keeps the per-image resources.
      fn create_swapchain(&mut self, next: &Next, session: xr::Session, size: PixelSize) -> Option<xr::Swapchain>;
      /// C++ `ReleaseSwapchainResources` for the current swapchain.
      fn release_swapchain_resources(&mut self);
      /// C++ `RenderLayers` with `RenderMode::ClearAndRender`.
      fn render_layers(&mut self, image_index: u32, size: PixelSize, frame: &okb_shm::Frame, sprites: &[LayerSprite]);
  }
  // swapchain.rs: shared by D3D11 and D3D12, as C++ D3D12 calls OpenXRD3D11Kneeboard::GetDXGIFormats
  pub(crate) fn dxgi_formats(next: &Next, session: xr::Session) -> (DXGI_FORMAT, DXGI_FORMAT); // (texture, rtv)
  /// xrCreateSwapchain + image count. Logs and returns None as C++ does; on a zero
  /// count it does NOT destroy the swapchain (quirk kept from 1b).
  pub(crate) fn create_xr_swapchain(next: &Next, session: xr::Session, size: PixelSize, format: DXGI_FORMAT) -> Option<(xr::Swapchain, u32)>;
  // kneeboard.rs
  pub(crate) struct Kneeboard<G: Graphics> { /* 1b fields minus the D3D11 ones, plus graphics: G */ }
  impl<G: Graphics> Kneeboard<G> {
      pub(crate) fn new(next: &Next, instance: xr::Instance, system: xr::SystemId, session: xr::Session, runtime_name: &str, graphics: G) -> Self;
      pub(crate) fn end_frame(&mut self, session: xr::Session, frame_end_info: *const xr::FrameEndInfo) -> xr::Result;
  }
  // d3d11/graphics.rs
  pub(crate) struct D3d11Graphics { /* device, ctx, renderer, shm, state, images */ }
  impl D3d11Graphics { pub(crate) fn new(binding: &xr::GraphicsBindingD3D11KHR) -> Self; }
  // lib.rs
  pub(crate) enum SessionKneeboard { D3d11(kneeboard::Kneeboard<D3d11Graphics>) }
  impl SessionKneeboard { fn end_frame(&mut self, session: xr::Session, info: *const xr::FrameEndInfo) -> xr::Result; }
  ```
- **Order and logging:**
  - `Kneeboard::new` keeps the 1b order and log lines: the `OpenXRKneeboard` part, then the caller constructs `G`. Move the `log("OpenXRD3D11Kneeboard::OpenXRD3D11Kneeboard")` line into `D3d11Graphics::new`, and call `D3d11Graphics::new` after the generic part, as C++'s base-then-derived order does.
  - `Kneeboard::drop` calls `graphics.release_swapchain_resources()` first, then destroys the spaces and the swapchain.
  - Update the `unsafe impl Send for SessionKneeboard` SAFETY comment: every variant owns its whole `Rc` graph and its COM interfaces.

- [ ] **Step 1: Run the baseline.** `cargo nextest run -p okb-xr-layer` and `ctest -C RelWithDebInfo -R "OpenXRLayer|RustLayerParity"`. Expected: all pass. Record the counts.
- [ ] **Step 2: Move the code.** Move the generic code to `Kneeboard<G>`, the D3D11 fields and `create_swapchain`/`render_layers` bodies to `D3d11Graphics`, and the format and swapchain-create helpers to `swapchain.rs`. No logic changes.
- [ ] **Step 3: Rerun Step 1.** Expected: the same counts, all pass. `cargo clippy --all-targets` is clean on both targets (`--target i686-pc-windows-msvc` too).
- [ ] **Step 4: Commit:** `refactor(okb-xr-layer): split the session kneeboard into frame logic and a Graphics trait`.

### Task 2: D3D12 sprite batch and upload ring

**Files:**
- Create: `src/d3d12/mod.rs`, `src/d3d12/upload.rs`, `src/d3d12/sprite_batch.rs`, `src/d3d12/tests.rs`
- Modify: `build.rs`, `Cargo.toml`, `src/lib.rs` (`pub mod d3d12;`), `third-party/corrosion.cmake`

**Interfaces:**
- Produces:
  ```rust
  /// Replaces DirectXTK12 `GraphicsMemory`: a persistently mapped upload heap,
  /// SLOTS x SLOT_BYTES, one fence value per slot.
  // ponytail: fixed 3 x 64 KiB ring; a batch is <= 16 sprites (~5 KiB). Grow slots if batches grow.
  pub(crate) struct UploadRing;
  impl UploadRing {
      pub(crate) const SLOTS: usize = 3;
      pub(crate) const SLOT_BYTES: u64 = 64 * 1024;
      pub(crate) fn new(device: &ID3D12Device) -> Self;
      /// Copies `bytes` into the current slot at `align`; returns its GPU virtual address.
      /// Panics if the slot is full.
      pub(crate) fn allocate(&mut self, bytes: &[u8], align: u64) -> u64;
      /// C++ `GraphicsMemory::Commit`: signals the slot's fence on `queue`, then moves to the
      /// next slot, first waiting (CPU, event) until that slot's last fence value completes.
      pub(crate) fn commit(&mut self, queue: &ID3D12CommandQueue);
  }
  pub(super) struct SpriteBatch;
  impl SpriteBatch {
      pub(super) fn new(device: &ID3D12Device, format: DXGI_FORMAT) -> Self;
      pub(super) fn begin(&mut self, list: &ID3D12GraphicsCommandList, rtv: D3D12_CPU_DESCRIPTOR_HANDLE, size: PixelSize);
      pub(super) fn clear(&mut self, color: [f32; 4]);
      pub(super) fn draw(&mut self, source: &ID3D12Resource, source_size: PixelSize, source_rect: &PixelRect, dest_rect: &PixelRect, tint: [f32; 4]);
      pub(super) fn end(&mut self, upload: &mut UploadRing);
  }
  ```
- **Values from `src/lib/D3D12/SpriteBatch.cpp` and `src/shaders/include/OpenKneeboard/Shaders/SpriteBatch.hpp`:**
  - **`Vertex`** is `#[repr(C)] { position: [f32; 4], color: [f32; 4], tex_coord: [f32; 2], texture_index: u32 }` (44 bytes). `position` is `[x, y, 0, 1]`.
  - **`BatchData`** has C++ `UniformBuffer`'s layout: `source_clamp` at 0, `source_dimensions` at 256, `target_dimensions` at 384, size 392. Pin it with `const _: () = assert!(offset_of!(..) == ..)`.
  - **Constants:** `MAX_SPRITES_PER_BATCH = 16`; `MAX_INFLIGHT_FRAMES = 2`; the SRV heap holds `16 * 2` descriptors; `heap_offset = (draw_count % 2) * 16`.
  - **Root signature:**
    - param 0 is a root CBV (`DATA_STATIC`, visibility ALL);
    - param 1 is a descriptor table of 16 SRVs (`DESCRIPTORS_VOLATILE`, visibility PIXEL);
    - one static sampler: `MIN_POINT_MAG_MIP_LINEAR`, all CLAMP, `ComparisonFunc NEVER`, `MaxLOD = D3D12_FLOAT32_MAX`;
    - flags: `ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT | DENY_DOMAIN | DENY_GEOMETRY | DENY_HULL`;
    - version 1.1.
  - **Blend:** every render target uses `ONE, INV_SRC_ALPHA, ADD` for both color and alpha, write mask ALL.
  - **Rasterizer and depth:** as in Global Constraints.
  - **Input layout:** `SV_Position` R32G32B32A32, `COLOR` R32G32B32A32, `TEXCOORD` R32G32, `TEXTURE_INDEX` R32_UINT, at the `Vertex` offsets.
  - **`end()`:**
    - panics if there are no sprites;
    - per sprite: `CreateShaderResourceView(source, None, ..)` at `heap_offset + i`;
    - `source_clamp[i] = ((l + 0.5)/w, (t + 0.5)/h, (r - 0.5)/w, (b - 0.5)/h)`;
    - six vertices `BL, TL, BR, TL, TR, BR`;
    - the CBV is allocated at 256 alignment and the vertices at 16;
    - then `IASetPrimitiveTopology(TRIANGLELIST)`, root CBV 0, `SetDescriptorHeaps(own heap)`, table 1 at `heap_offset`, `DrawInstanced(n, 1, 0, 0)`.
- **`build.rs`:**
  - Add `compile_sprite_batch_shaders()`, writing `sprite_batch_vs.dxil` and `sprite_batch_ps.dxil` with the flags in Global Constraints.
  - Add `find_dxc()`: `OKB_DXC`, else the newest SDK `x64\dxc.exe` (the same search as `find_fxc`).
  - Add `rerun-if-changed` for `SpriteBatch.hlsl`.
  - In `third-party/corrosion.cmake`, include `dxc.cmake` and add `"OKB_DXC=${DIRECTX_DXC_TOOL}"`.
- **Test helpers in `d3d12/tests.rs`:** `warp12() -> (ID3D12Device, ID3D12CommandQueue)` (`IDXGIFactory4::EnumWarpAdapter`, `D3D_FEATURE_LEVEL_11_0`), a 4×4 BGRA source texture upload, a render target in `RENDER_TARGET` state, and a readback that copies to a `READBACK` buffer with a 256-byte row pitch, then removes the padding.

- [ ] **Step 1: Write failing tests** in `d3d12/tests.rs`, mirroring `d3d11/tests.rs` with the same inputs, expected colors and `assert_near` (±1):
  - `sprite_copies_source_rect_to_dest_rect`
  - `opacity_and_tint_scale_premultiplied_color`
  - `blend_is_premultiplied_over`
  - `batch_data_layout_matches_cpp` (offsets 0/256/384, size 392)
  - `upload_ring_survives_more_frames_than_slots`: render `UploadRing::SLOTS + 2` frames back to back, each a different solid tint, without waiting between them. Then read back each frame's own target and assert its tint.
- [ ] **Step 2: Run** `cargo nextest run -p okb-xr-layer d3d12::`. Expected: FAIL (module missing).
- [ ] **Step 3: Implement** `UploadRing`, `SpriteBatch`, the `build.rs` shader step and the CMake env var.
- [ ] **Step 4: Run Step 2's command.** Expected: PASS. Run `cargo build --target i686-pc-windows-msvc -p okb-xr-layer`. Expected: OK.
- [ ] **Step 5: Commit:** `feat(okb-xr-layer): D3D12 sprite batch and upload ring`.

### Task 3: D3D12 SHM client and renderer

**Files:**
- Create: `src/d3d12/shm_client.rs`, `src/d3d12/renderer.rs`
- Modify: `src/d3d12/mod.rs`, `src/d3d12/tests.rs`

**Interfaces:**
- Consumes: `SpriteBatch`, `UploadRing` (Task 2); `okb_shm::{Reader, Frame, ConsumerKind::OpenXrD3d12, SWAPCHAIN_LENGTH}`.
- Produces:
  ```rust
  pub struct MappedFrame<'a> { pub config: &'a Config, pub texture: &'a ID3D12Resource, pub texture_size: PixelSize, pub fence: &'a ID3D12Fence, pub fence_in: u64 }
  pub struct ShmClient { /* reader, session_changed: Rc<Cell<bool>>, device, queue, frames */ }
  impl ShmClient {
      /// LUID: `GetAdapterLuid()`, packed as `(High as u32) << 32 | Low` (as in d3d11).
      pub fn new(device: &ID3D12Device, queue: &ID3D12CommandQueue) -> Option<Self>;
      pub fn reader(&mut self) -> &mut Reader<Box<dyn FnMut()>>;
      /// C++ `SHM::D3D12::Reader::Map`: `OpenSharedHandle` for the texture and the fence,
      /// cached per swapchain index until the handle changes.
      pub fn map<'a>(&'a mut self, frame: &'a Frame) -> MappedFrame<'a>;
  }
  // Drop, and `map` after a session change: C++ `DropResources`. Create a fence, Signal(1) on the
  // queue, wait on an event with INFINITE, then reset the cache.
  pub struct SwapchainImage { /* allocator, list, fence, fence_value: u64, rtv */ }
  impl SwapchainImage {
      /// C++ `SwapchainBufferResources(device, texture, rtvHandle, rtvFormat)`: creates a TEXTURE2D RTV,
      /// a DIRECT allocator and list, and a fence at 0. Names the list as C++ does.
      pub fn new(device: &ID3D12Device, texture: &ID3D12Resource, rtv: D3D12_CPU_DESCRIPTOR_HANDLE, rtv_format: DXGI_FORMAT) -> Self;
  }
  // Drop: if fence_value != 0 and incomplete, wait <= 5000 ms; assert the wait succeeded.
  pub struct SwapchainResources { pub size: PixelSize, pub rtv_heap: ID3D12DescriptorHeap, pub images: Vec<SwapchainImage> }
  pub struct Renderer { /* device, queue, sprite_batch, upload: UploadRing */ }
  impl Renderer {
      pub fn new(device: &ID3D12Device, queue: &ID3D12CommandQueue, dest_format: DXGI_FORMAT) -> Self;
      /// C++ `D3D12::Renderer::RenderLayers(..., ClearAndRender)` followed by `GraphicsMemory::Commit`.
      pub fn render_layers(&mut self, sr: &mut SwapchainResources, index: u32, frame: &MappedFrame, sprites: &[LayerSprite]);
  }
  ```
- **`render_layers` order (exactly C++):**
  1. If `fence_value != 0`, assert `GetCompletedValue() >= fence_value`, then reset the allocator and the list.
  2. `queue.Wait(frame.fence, frame.fence_in)`.
  3. `begin`, `clear([0; 4])`, one `draw` per sprite with the tint `config.tint[c] * sprite.opacity`, then `end`.
  4. `list.Close()`, `ExecuteCommandLists`, `Signal(image.fence, ++fence_value)`, `upload.commit(queue)`.
- **Indexing:** `images[index]` and `frames[frame.index]` panic out of range (C++ `.at()`).

- [ ] **Step 1: Write failing tests** in `d3d12/tests.rs`:
  - `map_opens_d3d11_shared_texture_and_fence`: reuse `d3d11::tests::shared` on a WARP D3D11 device, map in D3D12, and assert `texture_size` and `fence_in`.
  - `map_reuses_resources_until_handle_changes`: the same `ID3D12Resource` pointer for the same handle; a new one after the handle changes.
  - `session_change_waits_for_queue_then_drops_cache`: set `session_changed`, submit GPU work, then map. Assert the cached interfaces were replaced, and that a fence signaled on the queue before the map has completed by the time `map` returns.
  - `render_waits_on_gpu_for_feeder_fence`:
    1. Render with `fence_in = 1` on a feeder fence still at 0. Assert `render_layers` returns within 1 s, which proves it is not a CPU wait.
    2. Assert the image fence is not yet complete.
    3. Signal the feeder fence to 1 from the CPU, wait for the image fence, read back, and assert the pattern.
  - `image_fence_advances_per_render`: `fence_value` is 1, then 2, after two renders.
- [ ] **Step 2: Run** `cargo nextest run -p okb-xr-layer d3d12::`. Expected: the new tests FAIL.
- [ ] **Step 3: Implement** `ShmClient`, `SwapchainImage`, `SwapchainResources` and `Renderer`.
- [ ] **Step 4: Run Step 2's command.** Expected: PASS.
- [ ] **Step 5: Commit:** `feat(okb-xr-layer): D3D12 SHM client and renderer`.

### Task 4: D3D12 sessions

**Files:**
- Create: `src/d3d12/graphics.rs`
- Modify: `src/lib.rs`, `src/d3d12/mod.rs`, `src/tests.rs`, `src/test_support.rs`

**Interfaces:**
- Consumes: `Graphics`, `create_xr_swapchain`, `dxgi_formats` (Task 1); `ShmClient`, `Renderer`, `SwapchainResources`, `SwapchainImage` (Task 3).
- Produces:
  ```rust
  pub(crate) struct D3d12Graphics { /* device, queue, renderer, shm: Option<ShmClient>, resources: Option<SwapchainResources> */ }
  impl D3d12Graphics { pub(crate) fn new(binding: &xr::GraphicsBindingD3D12KHR) -> Self; }   // logs "OpenXRD3D12Kneeboard::OpenXRD3D12Kneeboard"
  impl Graphics for D3d12Graphics { .. }
  // lib.rs
  pub(crate) enum SessionKneeboard { D3d11(Kneeboard<D3d11Graphics>), D3d12(Kneeboard<D3d12Graphics>) }
  ```
- **`new`:** `Renderer::new(device, queue, DXGI_FORMAT_B8G8R8A8_UNORM)`, then `ShmClient::new(device, queue)`.
- **`create_swapchain`:**
  - Log `OpenXRD3D12Kneeboard::CreateSwapchain`, then `dxgi_formats`, then `create_xr_swapchain`.
  - Enumerate `xr::SwapchainImageD3D12KHR` images. On failure, or if `images[0].ty` is not `SWAPCHAIN_IMAGE_D3D12_KHR`, log, destroy the swapchain and return `None`.
  - `release_swapchain_resources()`.
  - Create an RTV heap of `count` descriptors (`D3D12_DESCRIPTOR_HEAP_FLAG_NONE`) and one `SwapchainImage` per image at `heap.cpu_start + i * increment`.
  - Name each texture `"OpenKneeboard D3D12 OpenXR swapchain #{n} subimage #{i}"`, where `n` comes from a process-wide `AtomicU64` incremented per swapchain.
- **`render_layers`:** `self.renderer.render_layers(resources, index, &shm.map(frame), sprites)`.
- **`xr_create_session` dispatch, in C++ order:**
  1. Search the chain for `GRAPHICS_BINDING_D3D11_KHR`. If it is found with a non-null device, create a D3D11 kneeboard.
  2. Otherwise, search again for `GRAPHICS_BINDING_D3D12_KHR`. If it is found with a non-null device, create a D3D12 kneeboard.
  3. Otherwise, log `Unsupported graphics API (this layer supports D3D11 and D3D12 only)` and the chain, as today.

  A D3D11 binding with a null device therefore falls through to D3D12.

- [ ] **Step 1: Write failing tests** in `src/tests.rs`:
  - `d3d12_session_creates_kneeboard`: a WARP D3D12 device and queue in an `XrGraphicsBindingD3D12KHR`. `xrCreateSession` returns SUCCESS and `has_kneeboard()` is true.
  - `d3d11_binding_with_null_device_falls_through_to_d3d12`: a chain of a null-device D3D11 binding, then a D3D12 binding. Expect a kneeboard.
  - `vulkan_session_passes_through`: replaces `d3d12_session_passes_through`, with the same assertions and a Vulkan binding. Keep `vulkan_functions_not_hooked`.
  - `d3d12_session_end_frame_without_feeder_forwards_untouched`: same as the D3D11 pass-through check, on the D3D12 session.
- [ ] **Step 2: Run** `cargo nextest run -p okb-xr-layer`. Expected: the new tests FAIL.
- [ ] **Step 3: Implement** `D3d12Graphics`, the enum variant and the dispatch.
- [ ] **Step 4: Run Step 2's command.** Expected: all PASS.
- [ ] **Step 5: Commit:** `feat(okb-xr-layer): D3D12 sessions get a kneeboard`.

### Task 5: C++ layer harness: D3D12 fake runtime (C++ layer only)

**Files:**
- Modify: `src/tests/OpenXRLayerHarness.hpp`, `src/tests/OpenXRLayerHarness.cpp`, `src/tests/OpenXRLayerParity_test.cpp`, `src/tests/CMakeLists.txt` (link `d3d12`), `.github/workflows/ci.yml`

**Interfaces:**
- Produces:
  ```cpp
  enum class HarnessGraphicsApi { D3D11, D3D12 };
  struct HarnessScript { /* existing fields */ HarnessGraphicsApi mGraphicsApi {HarnessGraphicsApi::D3D11}; };
  bool HarnessSupported(HarnessGraphicsApi = HarnessGraphicsApi::D3D11);
  std::string HarnessSkipMessage(HarnessGraphicsApi);   // replaces the constant; D3D11 text unchanged
  ```
- **D3D12 session in `RunHarness`:**
  - The feeder stays on the existing D3D11 device.
  - Create the D3D12 device on the **same adapter** (`IDXGIFactory4::EnumAdapterByLuid` with the D3D11 device's LUID, so it is WARP when the feeder is on WARP) and a DIRECT queue. Pass both in `XrGraphicsBindingD3D12KHR`.
- **Fake swapchain images:**
  - Committed `TEXTURE2D` resources, with the format from `TypelessFormat(format)`, `ALLOW_RENDER_TARGET`, in the `RENDER_TARGET` state.
  - `xrEnumerateSwapchainImages` fills `XrSwapchainImageD3D12KHR`.
- **`xrReleaseSwapchainImage`:**
  - Signal and wait for the queue, then record and execute: barrier `RENDER_TARGET -> COPY_SOURCE`, `CopyTextureRegion` into a READBACK buffer (256-byte row pitch), barrier back.
  - Wait again, map, remove the padding and record the pixels exactly as the D3D11 path does.
- **`xrDestroySession`:** fail the run if `GetDeviceRemovedReason() != S_OK` on the harness's device for the session's API.
- **Probe:** D3D12 is supported if the device creates and `OpenSharedHandle` reopens the D3D11 shared NT-handle texture and fence.

- [ ] **Step 1: Write failing tests** in `OpenXRLayerParity_test.cpp`, gated by `REQUIRE_HARNESS(HarnessGraphicsApi::D3D12)` with env var `OKB_REQUIRE_D3D12_HARNESS`:
  - `CppLayerD3D12.SingleLayerAppendsOneQuad`: the same script and assertions as `CppLayer.SingleLayerAppendsOneQuad`, with `mGraphicsApi = D3D12`.
  - `CppLayerD3D12.NoFeederPassesThrough`: mirrors `CppLayer.NoFeederPassesThrough`.
  - `CppLayerD3D12.PixelsMatchD3D11ForOneToOneCopy`: run the SingleLayer script through the C++ layer on both APIs. That script copies 1:1, so the pixels must match within ±1. This proves the D3D12 readback.
- [ ] **Step 2: Run** `ctest -C RelWithDebInfo -R CppLayerD3D12 --output-on-failure`. Expected: FAIL (no D3D12 path).
- [ ] **Step 3: Implement** the D3D12 path in the harness. Add `OKB_REQUIRE_D3D12_HARNESS: "1"` next to the D3D11 variable in `ci.yml`.
- [ ] **Step 4: Run Step 2's command, then the whole `OpenXRLayer*` suite.** Expected: all PASS; the D3D11 results are unchanged.
- [ ] **Step 5: Commit:** `test(harness): D3D12 fake runtime for the OpenXR layer harness`.

### Task 6: Rust D3D12 layer parity

**Files:**
- Modify: `src/tests/OpenXRLayerParity_test.cpp`, `docs/internals/rust-port-parity-contract.md`

**Interfaces:**
- Consumes: `HarnessGraphicsApi`, `HarnessSupported(api)` (Task 5); the Rust D3D12 sessions (Task 4).
- Produces: `RustLayerParity` as a value-parameterized suite: `class RustLayerParity : public ::testing::TestWithParam<HarnessGraphicsApi>`, `INSTANTIATE_TEST_SUITE_P(Apis, RustLayerParity, ::testing::Values(HarnessGraphicsApi::D3D11, HarnessGraphicsApi::D3D12))`. Each script sets `mGraphicsApi = GetParam()`. The swapchain-lifecycle test from `ae4171b0` becomes `TEST_P` too.

- [ ] **Step 1: Convert** every `TEST(RustLayerParity, X)` to `TEST_P(RustLayerParity, X)`. Change no script contents. `REQUIRE_HARNESS(GetParam())`.
- [ ] **Step 2: Run** `ctest -C RelWithDebInfo -R RustLayerParity --output-on-failure`. Expected: all `Apis/RustLayerParity.*/0` (D3D11) PASS. Any `/1` (D3D12) failure is a real parity bug: fix it in the Rust layer and never in the script, then rerun until every case passes.
- [ ] **Step 3: Update the parity contract.** "Layer recorded-frame comparison" now says every script runs for D3D11 and D3D12, pixels are compared against the C++ layer on the same API, and D3D12 runs on WARP in CI.
- [ ] **Step 4: Commit:** `test: run the Rust layer parity scripts on D3D12`.

### Task 7: Docs and the manual hardware test

**Files:**
- Modify: `docs/internals/rust-openxr-layer.md`

- [ ] **Step 1: Update the docs.** Change "Scope" to D3D11 and D3D12 (Vulkan still passes through until Phase 1d). Under "Manual hardware checklist", add a D3D12 block with the same items as the D3D11 one: `hello_xr -g D3D12`, and one 64-bit D3D12 OpenXR game (for example MSFS 2020 or 2024 in DX12 mode) for 10 minutes. Run it with each layer and compare.
- [ ] **Step 2: Verify the whole build.** Run a full CMake build (RelWithDebInfo), `ctest -C RelWithDebInfo`, then `cargo nextest run --workspace`, `cargo clippy --all-targets` (both targets) and `cargo fmt --check`. Expected: all green.
- [ ] **Step 3: Commit:** `docs: D3D12 scope and hardware checklist for the Rust OpenXR layer`.
- [ ] **Step 4: Hardware test** (needs the owner in the headset). Run the D3D12 block on Quest 3 + VDXR with each layer, then record the results under "Results" in the same format as the Phase 1b entry. Commit: `docs: record the Phase 1c hardware test results`.

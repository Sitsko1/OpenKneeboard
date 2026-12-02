# Phase 1d: Rust OpenXR Layer, Vulkan (Matching Behavior) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The Rust OpenXR layer (`okb-xr-layer`) appends the same quads and draws the same pixels as the C++ layer for Vulkan games that use `XR_KHR_vulkan_enable2`, completing Phase 1 (D3D11, D3D12, Vulkan).

**Architecture:**
- **New hooks:** `xrCreateVulkanInstanceKHR` and `xrCreateVulkanDeviceKHR` add the instance and device extensions and features the sprite batch and the SHM import need. They also record the game's `vkGetInstanceProcAddr` and allocator, and drive the process-wide `VulkanXRState` as C++ does. This is a pure `vulkan/create_info.rs` plus the hooks in `lib.rs`.
- **A Vulkan boundary (`vulkan/`):** ports of `Vulkan::SpriteBatch`, `SHM::Vulkan::Reader`, and the rendering half of `OpenXRVulkanKneeboard`, using `ash`. `VulkanGraphics` implements the 1c `Graphics` trait, and `xrCreateSession` adds Vulkan after D3D11 and D3D12, in the C++ order.
- **Proof of parity:** the C++ harness gains a Vulkan fake runtime, and `RustLayerParity` gains a Vulkan parameter. The Vulkan harness needs a GPU that imports D3D11 shared textures and fences, so it runs on hardware (locally), not in CI.

**Tech Stack:**
- Rust 1.99.1, `ash` 0.38 (new), `windows` 0.62, `openxr-sys` 0.11.
- SPIR-V from vcpkg's `directx-dxc`, committed to the repo (see Global Constraints).
- Corrosion, CMake + MSVC, GoogleTest.

**Spec:** `docs/superpowers/specs/2026-11-22-rust-port-plugins-passthrough-design.md` (4.1, 5 Phase 1, 6).
- **Definition of done:** `docs/internals/rust-port-parity-contract.md`.
- **Conventions:** the Phase 1b and 1c plans set them: `docs/superpowers/plans/2026-11-22-phase1b-rust-openxr-layer-d3d11.md` and `docs/superpowers/plans/2026-11-28-phase1c-rust-openxr-layer-d3d12.md`. Their Global Constraints apply unless a line below overrides them.
- **Branch:** `Rusify-5`, from `Rusify-4` (Phase 1c, PR #4, not yet merged).

## Global Constraints

- **No behavior changes, quirks included** (spec 5). Where C++ terminates (`fatal()`, a throwing `check_vkresult`/`check_xrresult`, `.at()`, a failed `StateMachine::Transition`), Rust panics, and the entry-point `guard` aborts. Quirks this plan keeps on purpose; each gets a `// Quirk kept from C++:` comment:
  - **`VulkanXRState`** is process-wide and never resets (C++ `TODO: these should all be part of the instance`). A second `xrCreateVulkanInstanceKHR` (`NoVKEnable2 -> VKEnable2Instance` from any other state) or a second `xrCreateVulkanDeviceKHR` **terminates the game**, as in C++.
  - **`SHM::Vulkan::DeviceCreateInfo`** sets `timelineSemaphore = VK_TRUE` **in place** in the game's own `VkPhysicalDeviceVulkan12Features` or `VkPhysicalDeviceTimelineSemaphoreFeaturesKHR` (a `const_cast` in C++). It prepends its own `VkPhysicalDeviceTimelineSemaphoreFeaturesKHR` only if neither is in the chain. `Vulkan::SpriteBatch::DeviceCreateInfo` does the same for descriptor indexing and dynamic rendering: copy its constructor's chain handling from `src/lib/Vulkan/SpriteBatch.cpp:668-716` exactly.
  - **One vertex buffer, one uniform buffer and one descriptor set** are rewritten every `End()`, even while an earlier frame's command buffer may still be executing.
  - **Sources are de-duplicated by image view.** Each source's `mSourceClamp`/`mSourceDimensions` come from the **first** sprite using it, so every layer (all layers share the one SHM texture) is clamped to the first layer's source rect.
  - **No layout transitions:** the imported SHM image is created `UNDEFINED` and sampled as `SHADER_READ_ONLY_OPTIMAL`, and the swapchain image is assumed to be `COLOR_ATTACHMENT_OPTIMAL` (the OpenXR rule for acquired images).
  - **An empty `End()` returns** without recording anything (D3D11/D3D12 terminate instead).
  - **The SHM image size** is `config.texture_size` from the frame, not queried from the handle.
  - **A second `CreateSwapchain`** while one is active, or `ReleaseSwapchainResources` on an inactive swapchain, terminates.
- **Session-change drop ordering** (the Phase 1c hardware fix, `7ae2a1d5`): the Vulkan SHM client's `DropResources` (`vkQueueWaitIdle` on the game's queue) runs in `Graphics::on_shm_read`, right after `maybe_get` and before any swapchain image is acquired. Never in `map`, except as the no-op fallback.
- **Parity bar** (the same as 1b and 1c): quads per the parity contract. Swapchain pixels within ±1 per 8-bit channel of the C++ layer **on the same API**.
- **`unsafe`** only in `lib.rs`, `next.rs`, `kneeboard.rs`, `swapchain.rs`, `d3d11/*`, `d3d12/*` and `vulkan/*` except `vulkan/create_info.rs`, which is `#![forbid(unsafe_code)]` (it builds owned structures; the raw-pointer splicing lives in the hooks). Each block has `// SAFETY:`.
- **Dependencies:** `ash = "0.38"` (new, `okb-xr-layer` only). Load functions only through the game's `vkGetInstanceProcAddr` (captured by the hooks, else `vulkan-1.dll`'s, as in C++). Never link the Vulkan loader. Device functions may come through `vkGetDeviceProcAddr` (C++ uses the instance-level entry points; not observable).
- **Shaders:** `src/shaders/SpriteBatch.hlsl` compiled exactly as `src/shaders/CMakeLists.txt` does for SPIR-V (`-spirv -T vs_6_0 -E SpriteVertexShader -D VK=1`, `-spirv -T ps_6_0 -E SpritePixelShader -D VK=1`, release flags). The Windows SDK dxc has SPIR-V disabled and CI's Rust job has no vcpkg, so the two `.spv` files are **committed** at `rust/crates/okb-xr-layer/shaders/sprite_batch_{vs,ps}.spv` and `include_bytes!`'d. A ctest (Task 2) fails if they differ from what vcpkg's dxc produces.
- **Both bitnesses** build. Vulkan tests and the Vulkan harness skip when no Vulkan device supports `VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT` import and D3D11-fence timeline-semaphore import. CI sets no `OKB_REQUIRE_VULKAN_HARNESS`, so it skips them. That is a known CI gap, covered by local hardware runs.
- `cargo clippy --all-targets` (x86_64 and i686) and `cargo fmt --check` are clean. US English.

## Review Focus

1. **A Vulkan game that creates a second OpenXR Vulkan instance or device in one process** (a VR toggle or a probe instance; MSFS made a new instance per VR entry in 1c testing). C++ terminates the game. Rust must terminate identically, and the docs must call it out for the Phase 2 fix. Pinned by `second_vulkan_instance_terminates` and `device_before_instance_terminates` (Task 1).
2. **A Vulkan game whose own `vkCreateDevice` chain already has `VkPhysicalDeviceVulkan12Features`.** Appending a second struct of the same type is invalid and can crash drivers. We must set the flag in place and append nothing. Pinned by `timeline_feature_set_in_place_in_vulkan12_features` and `timeline_feature_prepended_when_absent` (Task 1).
3. **A Vulkan game without `XR_KHR_vulkan_enable2`** (`vulkan_enable` 1, or Vulkan instance/device created without the hooks). No kneeboard, the frame forwarded untouched, no crash. Pinned by `vulkan_hooks_unsupported_without_enable2` and `vulkan_session_without_enable2_passes_through` (Tasks 1 and 4).
4. **OpenKneeboard restarting mid-session on Vulkan:** `vkQueueWaitIdle` must happen before our swapchain image is acquired (the 1c hardware bug). Pinned for every API by `on_shm_read_runs_before_swapchain_acquire` (Task 4), which the 1c fix lacks.
5. **Atlas resize on Vulkan:** `ReleaseSwapchainResources` waits on all image fences before the views go, and the "second swapchain" check must not fire, because release clears the resources first. Pinned by the Vulkan `AtlasResize` parity script (Task 6, hardware) and `atlas_resize_releases_before_create` (Task 4).

---

### Task 1: Vulkan instance and device hooks

**Files:**
- Create: `rust/crates/okb-xr-layer/src/vulkan/mod.rs`, `src/vulkan/create_info.rs`
- Modify: `src/next.rs` (add `create_vulkan_instance_khr`, `create_vulkan_device_khr`), `src/lib.rs`, `src/tests.rs`, `src/test_support.rs`, `Cargo.toml` (`ash`)

**Interfaces:**
- Produces:
  ```rust
  // vulkan/create_info.rs (#![forbid(unsafe_code)])
  pub(crate) const SPRITE_BATCH_INSTANCE_EXTENSIONS: &[&CStr];   // SpriteBatch::REQUIRED_INSTANCE_EXTENSIONS, same order
  pub(crate) const SPRITE_BATCH_DEVICE_EXTENSIONS: &[&CStr];     // SpriteBatch::REQUIRED_DEVICE_EXTENSIONS
  pub(crate) const SHM_INSTANCE_EXTENSIONS: &[&CStr];            // SHM::Vulkan::Reader::REQUIRED_INSTANCE_EXTENSIONS
  pub(crate) const SHM_DEVICE_EXTENSIONS: &[&CStr];              // SHM::Vulkan::Reader::REQUIRED_DEVICE_EXTENSIONS
  /// C++ `ExtendedCreateInfo` applied as `CombinedCreateInfo<SpriteBatch, SHM>`: the game's names in
  /// order, then each required name not already present, sprite batch first. Owns the strings.
  pub(crate) fn merged_extensions(game: &[&CStr], required: &[&[&CStr]]) -> Vec<CString>;
  /// What the device-chain pass must do for one feature struct (decided from sTypes; no pointers).
  pub(crate) enum FeaturePatch { SetInPlace { index: usize }, Prepend }
  pub(crate) fn timeline_semaphore_patch(chain: &[vk::StructureType]) -> FeaturePatch;
  // plus one function per SpriteBatch feature, mirroring SpriteBatch.cpp:668-716
  // lib.rs
  #[derive(Clone, Copy, PartialEq, Debug)] pub(crate) enum VulkanXrState { NoVkEnable2, VkEnable2Instance, VkEnable2InstanceAndDevice }
  pub(crate) struct VulkanGlobals { state: VulkanXrState, get_instance_proc_addr: Option<vk::PFN_vkGetInstanceProcAddr>, allocator: *const vk::AllocationCallbacks }
  pub(crate) static VULKAN: Mutex<VulkanGlobals>;   // process-wide, never reset (quirk)
  ```
- **Hooks:**
  - `xr_create_vulkan_instance_khr` / `xr_create_vulkan_device_khr` build a copy of the game's `Vk*CreateInfo` with the merged extension list and, for the device, the feature patches applied. They forward with `vulkanCreateInfo` pointing at the copy, and keep the copy and the strings alive until the call returns.
  - Then they record `pfnGetInstanceProcAddr` and `vulkanAllocator` if non-null.
  - **Instance:** records unconditionally, then calls `transition(NoVkEnable2 -> VkEnable2Instance)`.
  - **Device:** if the next call failed, returns before recording; otherwise transitions `VkEnable2Instance -> VkEnable2InstanceAndDevice`.
  - A transition from any other state panics, matching C++ `fatal`: `Unexpected state {:?}; expected {:?} -> {:?}`.
- **`xr_create_api_layer_instance`** sets a process-wide `HAVE_VULKAN_ENABLE2` flag: reset to false, then true if `XR_KHR_vulkan_enable2` is among the enabled extensions (C++ lines 833-847).
- **`xr_get_instance_proc_addr`** returns the two hooks only when `HAVE_VULKAN_ENABLE2` is set. When it isn't, it returns `ERROR_FUNCTION_UNSUPPORTED` without forwarding (C++ `HOOK_EXT_FUNC`).

- [ ] **Step 1: Write failing tests.**
  - In `create_info.rs`:
    - `extensions_keep_game_order_then_append_missing`
    - `extensions_are_not_duplicated`
    - `timeline_feature_set_in_place_in_vulkan12_features`
    - `timeline_feature_set_in_place_in_timeline_features`
    - `timeline_feature_prepended_when_absent`
    - the SpriteBatch feature equivalents
    - `required_lists_match_cpp` (exact names and order)
  - In `src/tests.rs` (fake next):
    - `vulkan_hooks_unsupported_without_enable2`
    - `vulkan_hooks_resolve_with_enable2` (replaces `vulkan_functions_not_hooked`)
    - `instance_hook_forwards_merged_extensions` (the fake next records the names it received)
    - `device_hook_does_not_transition_on_failure`
    - `second_vulkan_instance_terminates` and `device_before_instance_terminates`: call the hook's body function, not the `guard`ed export, and assert a panic with `std::panic::catch_unwind`.
- [ ] **Step 2: Run** `cargo nextest run -p okb-xr-layer`. Expected: the new tests FAIL.
- [ ] **Step 3: Implement.** Keep `VULKAN` separate from `STATE`, since C++ keeps these out of the instance (the quirk).
- [ ] **Step 4: Run Step 2's command**, then clippy on both targets. Expected: PASS, clean.
- [ ] **Step 5: Commit:** `feat(okb-xr-layer): XR_KHR_vulkan_enable2 instance and device hooks`.

### Task 2: Vulkan sprite batch and committed SPIR-V

**Files:**
- Create: `src/vulkan/sprite_batch.rs`, `src/vulkan/tests.rs`, `rust/crates/okb-xr-layer/shaders/sprite_batch_vs.spv`, `shaders/sprite_batch_ps.spv`, `src/tests/SpirvBlobs_test.cpp`
- Modify: `src/vulkan/mod.rs`, `src/tests/CMakeLists.txt`

**Interfaces:**
- Produces:
  ```rust
  pub(super) struct SpriteBatch;
  impl SpriteBatch {
      /// C++ `Vulkan::SpriteBatch(dispatch, physicalDevice, device, allocator, queueFamilyIndex, queueIndex)`.
      pub(super) fn new(instance: &ash::Instance, device: &ash::Device, physical_device: vk::PhysicalDevice,
                        allocator: Option<&vk::AllocationCallbacks>, queue_family_index: u32, queue_index: u32) -> Self;
      pub(super) fn begin(&mut self, cb: vk::CommandBuffer, target: vk::ImageView, size: PixelSize);
      pub(super) fn clear(&mut self, color: [f32; 4]);
      pub(super) fn draw(&mut self, source: vk::ImageView, source_size: PixelSize, source_rect: &PixelRect, dest_rect: &PixelRect, color: [f32; 4]);
      pub(super) fn end(&mut self);
  }
  ```
- **Values from `src/lib/Vulkan/SpriteBatch.cpp`:**
  - **Rasterizer:** `FILL`, `CULL_MODE_BACK`, `FRONT_FACE_CLOCKWISE`.
  - **Blend:** `ONE / ONE_MINUS_SRC_ALPHA / ADD` for color and alpha.
  - **Rendering:** dynamic rendering with color format `B8G8R8A8_UNORM`; dynamic state `VIEWPORT` and `SCISSOR`; topology `TRIANGLE_LIST`.
  - **Sampler:** `LINEAR/LINEAR`, mip `NEAREST`, U/V `CLAMP_TO_EDGE`, W `MIRRORED_REPEAT`.
  - **Descriptor set:** binding 0 `SAMPLER`, binding 1 `SAMPLED_IMAGE × 16` (`PARTIALLY_BOUND`), binding 2 `UNIFORM_BUFFER`.
  - **Buffers:** vertex (`sizeof(Vertex) * MaxVerticesPerBatch`) and uniform (392 bytes), both `DEVICE_LOCAL | HOST_VISIBLE | HOST_COHERENT`, persistently mapped. Terminate if no memory type matches (C++ `FindMemoryType` takes the first type whose flags contain all three).
  - **`end()`:** de-duplicate sources (the quirk); terminate if more than 16 sources; `memcpy` the vertices and uniforms; begin rendering with `LOAD`/`STORE` on `COLOR_ATTACHMENT_OPTIMAL`; viewport and scissor; bind the pipeline, the vertex buffer and the descriptor set after `UpdateDescriptorSets`; `CmdClearAttachments` if a clear is pending; draw; end rendering.
  - **Layouts:** `Vertex` (44 bytes) and `UniformBuffer` (392 bytes) are the same as the D3D12 port's; share one definition with `d3d12/sprite_batch.rs` instead of duplicating it.
- **SPIR-V:** generate the two `.spv` files with `build-*/vcpkg_installed/x64-windows-openkneeboard/tools/directx-dxc/dxc.exe` and the flags in Global Constraints, using `-Fo` (raw binary), and commit them. `SpirvBlobs.MatchSource` (C++ test) compiles the HLSL with `ThirdParty::dxc` at build time (a CMake custom command) and compares the bytes with the committed files.
- **Test device in `vulkan/tests.rs`:** a helper creates a Vulkan instance and device through `vulkan-1.dll` with the merged extension lists from Task 1, on the first physical device that supports the extensions. Tests skip with a message if none does, or if `vulkan-1.dll` is missing.

- [ ] **Step 1: Write failing tests** mirroring `d3d12/tests.rs`, with the same inputs, expected colors and ±1:
  - `sprite_copies_source_rect_to_dest_rect`
  - `opacity_and_tint_scale_premultiplied_color`
  - `blend_is_premultiplied_over`
  - `two_sprites_one_source_share_first_clamp` (the quirk, asserted)
  - `empty_end_records_nothing`
  - `more_than_16_sources_terminates`
- [ ] **Step 2: Run** `cargo nextest run -p okb-xr-layer vulkan::`. Expected: FAIL.
- [ ] **Step 3: Implement** the sprite batch. Generate and commit the `.spv` files, and add `SpirvBlobs_test.cpp` to `src/tests/CMakeLists.txt`.
- [ ] **Step 4: Run Step 2's command**, and `ctest -C RelWithDebInfo -R SpirvBlobs`. Expected: PASS on a Vulkan-capable machine; skipped with a message otherwise.
- [ ] **Step 5: Commit:** `feat(okb-xr-layer): Vulkan sprite batch with committed SPIR-V`.

### Task 3: Vulkan SHM client and renderer

**Files:**
- Create: `src/vulkan/shm_client.rs`, `src/vulkan/renderer.rs`
- Modify: `src/vulkan/mod.rs`, `src/vulkan/tests.rs`

**Interfaces:**
- Consumes: `SpriteBatch` (Task 2); `okb_shm::{Reader, Frame, ConsumerKind::OpenXrVulkan2, SWAPCHAIN_LENGTH}`.
- Produces:
  ```rust
  pub struct MappedFrame<'a> { pub config: &'a Config, pub image_view: vk::ImageView, pub size: PixelSize, pub semaphore: vk::Semaphore, pub semaphore_in: u64 }
  pub struct ShmClient;
  impl ShmClient {
      /// LUID from VkPhysicalDeviceIDProperties.deviceLUID (bit-cast); u64::MAX when !deviceLUIDValid.
      pub fn new(instance: &ash::Instance, device: &ash::Device, physical_device: vk::PhysicalDevice, queue: vk::Queue,
                 queue_family_index: u32, allocator: Option<&vk::AllocationCallbacks>) -> Option<Self>;
      pub fn reader(&mut self) -> &mut Reader<Box<dyn FnMut()>>;
      /// C++ OnSessionChanged -> DropResources: vkQueueWaitIdle, then clear the cache.
      pub fn drop_if_session_changed(&mut self);
      /// C++ SHM::Vulkan::Reader::Map; calls drop_if_session_changed first as a no-op fallback.
      pub fn map<'a>(&'a mut self, frame: &'a Frame) -> MappedFrame<'a>;
  }
  // Drop: DropResources.
  pub struct SwapchainImage { pub image: vk::Image, view: vk::ImageView, fence: vk::Fence, command_buffer: vk::CommandBuffer }
  pub struct Renderer;   // owns SpriteBatch, the command pool (TRANSIENT | RESET_COMMAND_BUFFER) and the growing command-buffer list
  impl Renderer {
      pub fn new(instance: &ash::Instance, device: &ash::Device, physical_device: vk::PhysicalDevice, queue: vk::Queue,
                 queue_family_index: u32, queue_index: u32, allocator: Option<&vk::AllocationCallbacks>) -> Self;
      /// C++ CreateSwapchain's per-image part: grows the command buffers, never shrinks; one view
      /// (B8G8R8A8_UNORM) and one signaled fence per image.
      pub fn images_for(&mut self, images: &[vk::Image]) -> Vec<SwapchainImage>;
      /// C++ WaitForAllFences (waitAll, UINT64_MAX).
      pub fn wait_for_all(&self, images: &[SwapchainImage]);
      /// C++ OpenXRVulkanKneeboard::RenderLayers.
      pub fn render_layers(&mut self, image: &SwapchainImage, size: PixelSize, frame: &MappedFrame, sprites: &[LayerSprite]);
  }
  ```
- **`map` import path, exactly `src/lib/SHM/Vulkan.cpp:58-218`:**
  - an external-memory image of type `D3D11_TEXTURE_BIT`, `MUTABLE_FORMAT`, `B8G8R8A8_UNORM`, `SAMPLED`, exclusive to the queue family, `UNDEFINED`;
  - `GetImageMemoryRequirements2KHR`, then `GetMemoryWin32HandlePropertiesKHR`;
  - a memory type with `DEVICE_LOCAL` (terminate if none);
  - a dedicated import allocation, then `BindImageMemory2KHR`;
  - an image view;
  - a timeline semaphore imported with `D3D11_FENCE_BIT`.
- **`render_layers` order (exactly C++):** begin the command buffer (`ONE_TIME_SUBMIT`); sprite batch begin and clear; `map`; one draw per sprite with tint `config.tint[c] * opacity`; end; end the buffer; `ResetFences`; `QueueSubmit` waiting on `semaphore` at `semaphore_in` (`ALL_GRAPHICS` stage, timeline submit info), signaling the image fence.

- [ ] **Step 1: Write failing tests** (skip like Task 2; the feeder is `d3d11::tests::shared`):
  - `map_imports_d3d11_texture_and_fence`
  - `map_reuses_resources_until_handle_changes`
  - `drop_if_session_changed_waits_for_queue_and_clears_cache` (gate the queue with a timeline semaphore signaled from a scoped thread, as in 1c)
  - `render_waits_on_gpu_for_feeder_semaphore` (`render_layers` returns within 1 s while the feeder fence is unsignaled; pixels are right once signaled)
  - `command_buffers_grow_and_are_reused` (3 images, then 2: 3 buffers kept)
- [ ] **Step 2: Run** `cargo nextest run -p okb-xr-layer vulkan::`. Expected: the new tests FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run Step 2's command.** Expected: PASS (or skip with a message).
- [ ] **Step 5: Commit:** `feat(okb-xr-layer): Vulkan SHM client and renderer`.

### Task 4: Vulkan sessions

**Files:**
- Create: `src/vulkan/graphics.rs`
- Modify: `src/lib.rs`, `src/swapchain.rs`, `src/graphics.rs` (`release_on_drop`), `src/kneeboard.rs` (`Drop` calls `release_on_drop`; new tests), `src/d3d11/graphics.rs`, `src/d3d12/graphics.rs`, `src/tests.rs`, `src/test_support.rs`

**Interfaces:**
- Consumes: Task 1 globals; `ShmClient`, `Renderer`, `SwapchainImage` (Task 3); `Graphics` (1c).
- Produces:
  ```rust
  // swapchain.rs: generalized; D3D11/D3D12 pass i64::from(texture_format.0) and COLOR_ATTACHMENT
  pub(crate) fn create_xr_swapchain(next: &Next, session: xr::Session, size: PixelSize, format: i64, usage: xr::SwapchainUsageFlags) -> Option<(xr::Swapchain, u32)>;
  // vulkan/graphics.rs
  pub(crate) struct VulkanGraphics;   // ShmClient, Renderer, Option<(xr::Swapchain, Vec<SwapchainImage>, PixelSize)>
  impl VulkanGraphics {
      pub(crate) fn new(binding: &xr::GraphicsBindingVulkanKHR, get_instance_proc_addr: vk::PFN_vkGetInstanceProcAddr,
                        allocator: *const vk::AllocationCallbacks) -> Self;  // logs "OpenXRVulkanKneeboard::OpenXRVulkanKneeboard"
  }
  impl Graphics for VulkanGraphics { .. }
  // lib.rs: SessionKneeboard gains Vulkan(Kneeboard<VulkanGraphics>)
  ```
- **`create_swapchain`:**
  - Terminates if a swapchain is already active (`Asked to create a second swapchain`).
  - Format `VK_FORMAT_B8G8R8A8_SRGB` (50); usage `COLOR_ATTACHMENT | TRANSFER_DST | MUTABLE_FORMAT`.
  - On a zero image count: no destroy (quirk).
  - Enumerates `XrSwapchainImageVulkanKHR`. On failure, or if `images[0].ty` is not `SWAPCHAIN_IMAGE_VULKAN_KHR`, destroys and returns `None`.
  - Then `renderer.images_for`.
- **`release_swapchain_resources`:** terminates if none is active (`Asked to destroy an inactive swapchain`); otherwise `wait_for_all`, then clear.
  - The generic `Kneeboard::drop` calls it unconditionally, but C++ `~OpenXRVulkanKneeboard` only calls `WaitForAllFences`. So `Drop for VulkanGraphics` waits on the fences, and `release_swapchain_resources` is a no-op when nothing is active **only when called from `Kneeboard::drop`**. Add `Graphics::release_on_drop(&mut self)`, defaulting to `release_swapchain_resources()`, and override it for Vulkan to `wait_for_all` plus clear.
- **`on_shm_read`:** `shm.drop_if_session_changed()`.
- **`render_layers`:** `renderer.render_layers(&images[index], size, &shm.map(frame), sprites)`.
- **`xr_create_session` dispatch:** after D3D11 and D3D12, search for `GRAPHICS_BINDING_VULKAN_KHR`, with the C++ checks in order:
  1. `VulkanXrState` must be `VkEnable2InstanceAndDevice`; the other states log their C++ warnings and return.
  2. No recorded `vkGetInstanceProcAddr`: load `vulkan-1.dll` (`LoadLibraryW`, kept loaded) and `GetProcAddress("vkGetInstanceProcAddr")`, with the C++ log lines; return if absent.
  3. A null `device` logs `Found Vulkan, but did not find a device` and returns.
  4. A null allocator logs `Launching Vulkan without a specified allocator`.

- [ ] **Step 1: Write failing tests.**
  - `on_shm_read_runs_before_swapchain_acquire`: a recording `Graphics` and the fake next record the call order. The recording `Graphics` owns a real `okb_shm::Reader` on test-only SHM names, fed in-process by the `okb-shm` writer (as the `okb-shm` tests do), so the first read is a session change. Expect `on_shm_read` before `xrAcquireSwapchainImage`, for the generic `Kneeboard` (so D3D11, D3D12 and Vulkan).
  - `atlas_resize_releases_before_create`: recording `Graphics`; expect `release_swapchain_resources`, then `xrDestroySwapchain`, then `create_swapchain`.
  - `vulkan_session_without_enable2_passes_through`: state `NoVkEnable2`; no kneeboard; the frame is forwarded untouched.
  - `vulkan_session_creates_kneeboard`: skipped without a capable device; drives the hooks with a real instance and device.
  - `null_vulkan_device_passes_through`.
- [ ] **Step 2: Run** `cargo nextest run -p okb-xr-layer`. Expected: the new tests FAIL.
- [ ] **Step 3: Implement.** Generalize `create_xr_swapchain` and update the two D3D callers. Add the trait method and `VulkanGraphics`, plus the dispatch.
- [ ] **Step 4: Run Step 2's command**, clippy (both targets), and `ctest -C RelWithDebInfo -R "RustLayerParity|CppLayer"` (D3D11/D3D12 unchanged). Expected: all PASS.
- [ ] **Step 5: Commit:** `feat(okb-xr-layer): Vulkan sessions get a kneeboard`.

### Task 5: C++ harness: Vulkan fake runtime (C++ layer only)

**Files:**
- Modify: `src/tests/OpenXRLayerHarness.hpp`, `.cpp`, `src/tests/OpenXRLayerParity_test.cpp`, `src/tests/CMakeLists.txt`

**Interfaces:**
- Produces: `HarnessGraphicsApi::Vulkan`; `HarnessSupported(Vulkan)`; `HarnessSkipMessage(Vulkan)`; the `OKB_REQUIRE_VULKAN_HARNESS` env var (not set in CI).
- **The fake runtime as a Vulkan game would see it:**
  - It enables `XR_KHR_vulkan_enable2` and implements `xrCreateVulkanInstanceKHR` and `xrCreateVulkanDeviceKHR`, calling the real `vkCreateInstance`/`vkCreateDevice` with the create info **as the layer passed it**, so the layer's extension merge is exercised.
  - It records the extension names it received.
  - It uses the physical device whose LUID matches the D3D11 feeder.
  - The harness calls the layer's hooks before `xrCreateSession`, as a game does.
- **Swapchain images:** `VkImage`s in `B8G8R8A8_SRGB`, `MUTABLE_FORMAT`, color-attachment and transfer usage, moved to `COLOR_ATTACHMENT_OPTIMAL` once at creation.
- **`xrReleaseSwapchainImage`:** `vkQueueWaitIdle`, then copy to a host-visible buffer (`COLOR_ATTACHMENT_OPTIMAL -> TRANSFER_SRC_OPTIMAL`, copy, back) and record pixels exactly as the D3D paths do.
- **Probe:** Vulkan is supported if a device imports the D3D11 shared texture (`D3D11_TEXTURE_BIT`) and the fence (`D3D11_FENCE_BIT`) and has the merged extensions.

- [ ] **Step 1: Write failing tests:**
  - `CppLayerVulkan.SingleLayerAppendsOneQuad`
  - `CppLayerVulkan.NoFeederPassesThrough`
  - `CppLayerVulkan.LayerAddsRequiredExtensions` (the recorded names contain every required extension)
  - `CppLayerVulkan.PixelsMatchD3D11ForOneToOneCopy` (with the 1c R5 fallback: compare with `MakePattern` if the shaders legitimately differ)
- [ ] **Step 2: Run** `ctest -C RelWithDebInfo -R CppLayerVulkan --output-on-failure`. Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run Step 2's command, then the whole `OpenXRLayer|Parity|CppLayer` set.** Expected: PASS (D3D unchanged).
- [ ] **Step 5: Commit:** `test(harness): Vulkan fake runtime for the OpenXR layer harness`.

### Task 6: Rust Vulkan layer parity

**Files:**
- Modify: `src/tests/OpenXRLayerParity_test.cpp`, `docs/internals/rust-port-parity-contract.md`

- [ ] **Step 1: Add the parameter.** Add `HarnessGraphicsApi::Vulkan` to `INSTANTIATE_TEST_SUITE_P(Apis, RustLayerParity, ...)`, and give `PrintTo` a `Vulkan` name. Change no script.
- [ ] **Step 2: Run** `OKB_REQUIRE_VULKAN_HARNESS=1 ctest -C RelWithDebInfo -R RustLayerParity --output-on-failure` on the local GPU. Every `/Vulkan` case must pass. A failure is a parity bug: fix it in the Rust layer, never in a script (1c ruling R3).
- [ ] **Step 3: Update the parity contract.** Scripts run for D3D11, D3D12 and Vulkan. Vulkan runs on hardware only; CI skips it (record the gap). List the Vulkan quirks from Global Constraints under the C++ behavior that Phase 1 keeps.
- [ ] **Step 4: Commit:** `test: run the Rust layer parity scripts on Vulkan`.

### Task 7: Docs and the manual hardware test

**Files:**
- Modify: `docs/internals/rust-openxr-layer.md`

- [ ] **Step 1: Update the docs.** Change "Scope" to D3D11, D3D12 and Vulkan (`XR_KHR_vulkan_enable2` only). Add a warning: a Vulkan game that creates a second OpenXR Vulkan instance terminates, with both layers, until Phase 2. Add a Vulkan block to the checklist:
  - `hello_xr -g Vulkan2`. The current `hello_xr` build has no Vulkan; rebuild it with the Vulkan SDK headers.
  - One 64-bit Vulkan OpenXR game if available (for example X-Plane 12), for 10 minutes, with each layer.
  - Several VR entries and exits in one game process, expected to terminate with **both** layers (the quirk), recorded, not treated as a failure.
- [ ] **Step 2: Verify the whole build.** Run the full CMake build, `ctest -C RelWithDebInfo` (also with `OKB_REQUIRE_VULKAN_HARNESS=1` locally), `cargo nextest run --workspace`, `cargo clippy --all-targets` (both targets) and `cargo fmt --check`. Expected: all green.
- [ ] **Step 3: Commit:** `docs: Vulkan scope and hardware checklist for the Rust OpenXR layer`.
- [ ] **Step 4: Hardware test** (needs the owner in the headset), recorded under "Results" in the 1c format. Capture `OutputDebugString` for both layers (C++ needs `AlwaysWriteToDebugStream`), and compare `xrEndFrame` failures per session, as the 1c MSFS comparison did.

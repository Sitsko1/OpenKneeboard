//! C++ `D3D12::Renderer` (`src/lib/D3D12/Renderer.cpp`).
#![allow(unsafe_code)]

use okb_shm::wire::PixelSize;
use windows::Win32::Foundation::WAIT_OBJECT_0;
use windows::Win32::Graphics::Direct3D12::*;
use windows::Win32::Graphics::Dxgi::Common::DXGI_FORMAT;
use windows::Win32::System::Threading::{CreateEventW, WaitForSingleObject};
use windows::core::{Owned, PCWSTR, w};

use super::MappedFrame;
use super::shm_client::wait_for_queue;
use super::sprite_batch::SpriteBatch;
use super::upload::UploadRing;
use crate::compose::LayerSprite;

/// C++ `SwapchainBufferResources`.
pub struct SwapchainImage {
    allocator: ID3D12CommandAllocator,
    list: ID3D12GraphicsCommandList,
    pub fence: ID3D12Fence,
    /// The value `fence` reaches once this image's last render has finished; 0 before any.
    pub fence_value: u64,
    pub rtv: D3D12_CPU_DESCRIPTOR_HANDLE,
}

impl SwapchainImage {
    /// # Panics
    /// On HRESULT failure.
    pub fn new(
        device: &ID3D12Device,
        texture: &ID3D12Resource,
        rtv: D3D12_CPU_DESCRIPTOR_HANDLE,
        rtv_format: DXGI_FORMAT,
    ) -> Self {
        let desc = D3D12_RENDER_TARGET_VIEW_DESC {
            Format: rtv_format,
            ViewDimension: D3D12_RTV_DIMENSION_TEXTURE2D,
            Anonymous: D3D12_RENDER_TARGET_VIEW_DESC_0 {
                Texture2D: D3D12_TEX2D_RTV {
                    MipSlice: 0,
                    PlaneSlice: 0,
                },
            },
        };
        // SAFETY: live device and texture; `rtv` is a CPU descriptor handle the
        // caller owns, and `desc` outlives the call.
        unsafe {
            device.CreateRenderTargetView(texture, Some(&desc), rtv);
            let allocator: ID3D12CommandAllocator = device
                .CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT)
                .expect("CreateCommandAllocator");
            let list: ID3D12GraphicsCommandList = device
                .CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, &allocator, None)
                .expect("CreateCommandList");
            // C++ ignores the result.
            let _ = list.SetName(w!(
                "OpenKneeboard::D3D12::SwapchainBufferResources::SwapchainBufferResources"
            ));
            Self {
                allocator,
                list,
                fence: device
                    .CreateFence(0, D3D12_FENCE_FLAG_NONE)
                    .expect("CreateFence"),
                fence_value: 0,
                rtv,
            }
        }
    }
}

impl Drop for SwapchainImage {
    fn drop(&mut self) {
        // A panic while unwinding aborts the process: skip the work that can
        // panic, leaking or freeing early rather than taking the game down.
        if std::thread::panicking() {
            return;
        }
        // SAFETY: live fence; `event` is a valid auto-reset event that outlives the wait.
        unsafe {
            if self.fence_value != 0 && self.fence.GetCompletedValue() < self.fence_value {
                let event =
                    Owned::new(CreateEventW(None, false, false, PCWSTR::null()).expect("event"));
                self.fence
                    .SetEventOnCompletion(self.fence_value, *event)
                    .expect("SetEventOnCompletion");
                let result = WaitForSingleObject(*event, 5000);
                assert_eq!(result, WAIT_OBJECT_0, "Wait result: {:#010x}", result.0);
            }
        }
    }
}

/// C++ `SwapchainResources`.
pub struct SwapchainResources {
    pub size: PixelSize,
    // `images` drops before `rtv_heap`, as C++ destroys the buffers before the heap.
    pub images: Vec<SwapchainImage>,
    pub rtv_heap: ID3D12DescriptorHeap,
}

pub struct Renderer {
    device: ID3D12Device,
    queue: ID3D12CommandQueue,
    sprite_batch: SpriteBatch,
    upload: UploadRing,
}

impl Renderer {
    /// # Panics
    /// On HRESULT failure.
    pub fn new(
        device: &ID3D12Device,
        queue: &ID3D12CommandQueue,
        dest_format: DXGI_FORMAT,
    ) -> Self {
        Self {
            device: device.clone(),
            queue: queue.clone(),
            sprite_batch: SpriteBatch::new(device, dest_format),
            upload: UploadRing::new(device),
        }
    }

    /// C++ `RenderLayers` with `RenderMode::ClearAndRender`, then `GraphicsMemory::Commit`.
    ///
    /// # Panics
    /// On HRESULT failure, an `index` past `sr.images` (C++ `.at()`), or if the
    /// image's previous render hasn't finished (C++ `OPENKNEEBOARD_ALWAYS_ASSERT`).
    pub fn render_layers(
        &mut self,
        sr: &mut SwapchainResources,
        index: u32,
        frame: &MappedFrame,
        sprites: &[LayerSprite],
    ) {
        let image = &mut sr.images[index as usize];
        // SAFETY: live allocator, list, fence and queue; the list is closed
        // whenever `fence_value != 0`, and the asserted fence value means the GPU
        // has finished with the allocator.
        unsafe {
            if image.fence_value != 0 {
                let minimum = image.fence_value;
                let actual = image.fence.GetCompletedValue();
                assert!(actual >= minimum, "Required {actual} >= {minimum}");
                image.allocator.Reset().expect("Reset(allocator)");
                image
                    .list
                    .Reset(&image.allocator, None)
                    .expect("Reset(list)");
            }
        }
        // ponytail: C++ first binds `frame.mShaderResourceViewHeap` (the SHM reader's
        // SRV heap); the sprite batch binds its own heap, so neither is ported.

        let batch = &mut self.sprite_batch;
        batch.begin(&image.list, image.rtv, sr.size);
        batch.clear([0.0; 4]);
        let tint = frame.config.tint;
        for sprite in sprites {
            batch.draw(
                frame.texture,
                frame.texture_size,
                &sprite.source_rect,
                &sprite.dest_rect,
                tint.map(|c| c * sprite.opacity),
            );
        }
        batch.end(&mut self.upload);

        image.fence_value += 1;
        // SAFETY: the list is open and records only live resources; live queue and fence.
        unsafe {
            image.list.Close().expect("Close");
            self.queue
                .ExecuteCommandLists(&[Some(image.list.clone().into())]);
            self.queue
                .Signal(&image.fence, image.fence_value)
                .expect("Signal");
        }
        self.upload.commit(&self.queue);
    }
}

impl Drop for Renderer {
    /// Idles the queue before the upload ring frees its buffer. C++ DirectXTK
    /// `GraphicsMemory` defers that release until the GPU finishes instead.
    fn drop(&mut self) {
        // A panic while unwinding aborts the process: skip the work that can
        // panic, leaking or freeing early rather than taking the game down.
        if std::thread::panicking() {
            return;
        }
        wait_for_queue(&self.device, &self.queue);
    }
}

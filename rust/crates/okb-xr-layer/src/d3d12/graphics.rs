//! The D3D12 half of the session kneeboard: C++ `OpenXRD3D12Kneeboard`.
#![allow(unsafe_code)]

use std::ptr;
use std::sync::atomic::{AtomicU64, Ordering};

use okb_shm::wire::PixelSize;
use openxr_sys as xr;
use windows::Win32::Graphics::Direct3D12::{
    D3D12_DESCRIPTOR_HEAP_DESC, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
    ID3D12CommandQueue, ID3D12DescriptorHeap, ID3D12Device, ID3D12Resource,
};
use windows::Win32::Graphics::Dxgi::Common::DXGI_FORMAT_B8G8R8A8_UNORM;
use windows::core::{HSTRING, Interface};

use super::{Renderer, ShmClient, SwapchainImage, SwapchainResources};
use crate::compose::LayerSprite;
use crate::graphics::Graphics;
use crate::swapchain::{create_xr_swapchain, dxgi_formats};
use crate::{Next, failed, log};

/// C++ `sSwapChainCount`.
static SWAPCHAIN_COUNT: AtomicU64 = AtomicU64::new(0);

pub(crate) struct D3d12Graphics {
    device: ID3D12Device,
    renderer: Renderer,
    shm: Option<ShmClient>,
    /// C++ `mSwapchainResources` for the current swapchain.
    resources: Option<SwapchainResources>,
}

impl D3d12Graphics {
    /// C++ `OpenXRD3D12Kneeboard` constructor.
    ///
    /// # Panics
    /// If a D3D12 call fails (C++ `check_hresult`).
    pub(crate) fn new(binding: &xr::GraphicsBindingD3D12KHR) -> Self {
        log("OpenXRD3D12Kneeboard::OpenXRD3D12Kneeboard");
        // SAFETY: the caller checked `binding.device` is non-null; the game
        // keeps it alive for the session, and `clone` adds our reference.
        let device = unsafe { ID3D12Device::from_raw_borrowed(&binding.device) }
            .expect("null D3D12 device")
            .clone();
        // SAFETY: as for the device; the queue is the game's live queue.
        let queue = unsafe { ID3D12CommandQueue::from_raw_borrowed(&binding.queue) }
            .expect("null D3D12 queue")
            .clone();
        let renderer = Renderer::new(&device, &queue, DXGI_FORMAT_B8G8R8A8_UNORM);
        let shm = ShmClient::new(&device, &queue);
        Self {
            device,
            renderer,
            shm,
            resources: None,
        }
    }
}

impl Graphics for D3d12Graphics {
    // ponytail: stub until Task 3 (D3D11) / Task 4 (D3D12) / Task 5 (Vulkan) polls the real fence
    fn frame_ready(&mut self, _: &okb_shm::Frame) -> bool {
        true
    }
    // ponytail: stub until Task 3 (D3D11) / Task 4 (D3D12) / Task 5 (Vulkan) polls the real fence
    fn can_redraw(&self, _: &okb_shm::Frame) -> bool {
        true
    }
    fn shm_reader(&mut self) -> Option<&mut okb_shm::v2::Reader<Box<dyn FnMut()>>> {
        self.shm.as_mut().map(ShmClient::reader)
    }

    fn on_shm_read(&mut self) {
        if let Some(shm) = self.shm.as_mut() {
            shm.drop_if_session_changed();
        }
    }

    /// C++ `OpenXRD3D12Kneeboard::CreateSwapchain`; `None` is C++ `nullptr`.
    fn create_swapchain(
        &mut self,
        next: &Next,
        session: xr::Session,
        size: PixelSize,
    ) -> Option<xr::Swapchain> {
        log("OpenXRD3D12Kneeboard::CreateSwapchain");
        let (texture_format, rtv_format) = dxgi_formats(next, session);
        let (swapchain, mut count) = create_xr_swapchain(
            next,
            session,
            size,
            i64::from(texture_format.0),
            xr::SwapchainUsageFlags::COLOR_ATTACHMENT,
        )?;
        let enumerate = next
            .enumerate_swapchain_images
            .expect("xrEnumerateSwapchainImages");

        let mut images = vec![
            xr::SwapchainImageD3D12KHR {
                ty: xr::StructureType::SWAPCHAIN_IMAGE_D3D12_KHR,
                next: ptr::null_mut(),
                texture: ptr::null_mut(),
            };
            count as usize
        ];
        // SAFETY: `images` holds `count` D3D12 image structs.
        let result = unsafe { enumerate(swapchain, count, &mut count, images.as_mut_ptr().cast()) };
        let destroy = next.destroy_swapchain.expect("xrDestroySwapchain");
        if failed(result) {
            log(&format!(
                "Failed to enumerate images in swapchain: {result:?}"
            ));
            // SAFETY: the swapchain created above.
            unsafe { destroy(swapchain) };
            return None;
        }
        if images[0].ty != xr::StructureType::SWAPCHAIN_IMAGE_D3D12_KHR {
            log("Swap chain is not a D3D12 swapchain");
            // SAFETY: the swapchain created above.
            unsafe { destroy(swapchain) };
            return None;
        }

        self.release_swapchain_resources();
        // SAFETY: plain COM calls on a live device.
        let (heap, increment) = unsafe {
            let heap: ID3D12DescriptorHeap = self
                .device
                .CreateDescriptorHeap(&D3D12_DESCRIPTOR_HEAP_DESC {
                    Type: D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
                    NumDescriptors: count,
                    Flags: D3D12_DESCRIPTOR_HEAP_FLAG_NONE,
                    NodeMask: 0,
                })
                .expect("CreateDescriptorHeap");
            (
                heap,
                self.device
                    .GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV),
            )
        };
        // SAFETY: plain COM call on a live heap.
        let start = unsafe { heap.GetCPUDescriptorHandleForHeapStart() };

        let this_swapchain = SWAPCHAIN_COUNT.fetch_add(1, Ordering::Relaxed);
        let images = images[..count as usize]
            .iter()
            .enumerate()
            .map(|(i, image)| {
                // SAFETY: the runtime's live swapchain texture; `clone` adds our reference.
                let texture = unsafe { ID3D12Resource::from_raw_borrowed(&image.texture) }
                    .expect("null swapchain texture")
                    .clone();
                let mut rtv = start;
                rtv.ptr += i * increment as usize;
                let image = SwapchainImage::new(&self.device, &texture, rtv, rtv_format);
                // SAFETY: plain COM call on a live resource. C++ ignores the result.
                let _ = unsafe {
                    texture.SetName(&HSTRING::from(format!(
                        "OpenKneeboard D3D12 OpenXR swapchain #{this_swapchain} subimage #{i}"
                    )))
                };
                image
            })
            .collect();
        self.resources = Some(SwapchainResources {
            size,
            images,
            rtv_heap: heap,
        });
        Some(swapchain)
    }

    fn release_swapchain_resources(&mut self) {
        self.resources = None;
    }

    /// C++ `OpenXRD3D12Kneeboard::RenderLayers`.
    fn render_layers(
        &mut self,
        image_index: u32,
        _size: PixelSize,
        frame: &okb_shm::Frame,
        sprites: &[LayerSprite],
    ) {
        let shm = self.shm.as_mut().expect("no SHM client");
        let mapped = shm.map(frame);
        let resources = self.resources.as_mut().expect("no swapchain resources");
        self.renderer
            .render_layers(resources, image_index, &mapped, sprites);
    }
}

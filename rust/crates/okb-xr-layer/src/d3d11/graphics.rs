//! The D3D11 half of the session kneeboard: C++ `OpenXRD3D11Kneeboard`.
#![allow(unsafe_code)]

use std::ptr;

use okb_shm::wire::PixelSize;
use openxr_sys as xr;
use windows::Win32::Graphics::Direct3D11::{
    D3D11_RENDER_TARGET_VIEW_DESC, D3D11_RENDER_TARGET_VIEW_DESC_0, D3D11_RTV_DIMENSION_TEXTURE2D,
    D3D11_TEX2D_RTV, ID3D11Device, ID3D11DeviceContext1, ID3D11Texture2D,
};
use windows::core::Interface;

use super::{DeviceContextState, Renderer, ShmClient, SwapchainImage};
use crate::compose::LayerSprite;
use crate::graphics::Graphics;
use crate::swapchain::{create_xr_swapchain, dxgi_formats};
use crate::{Next, failed, log};

pub(crate) struct D3d11Graphics {
    device: ID3D11Device,
    ctx: ID3D11DeviceContext1,
    renderer: Renderer,
    shm: Option<ShmClient>,
    state: DeviceContextState,
    /// C++ `mSwapchainResources` for the current swapchain.
    images: Vec<SwapchainImage>,
}

impl D3d11Graphics {
    /// C++ `OpenXRD3D11Kneeboard` constructor.
    ///
    /// # Panics
    /// If a D3D11 call fails (C++ `check_hresult`).
    pub(crate) fn new(binding: &xr::GraphicsBindingD3D11KHR) -> Self {
        log("OpenXRD3D11Kneeboard::OpenXRD3D11Kneeboard");
        // SAFETY: the caller checked `binding.device` is non-null; the game
        // keeps it alive for the session, and `cloned` adds our reference.
        let device = unsafe { ID3D11Device::from_raw_borrowed(&binding.device) }
            .expect("null D3D11 device")
            .clone();
        // SAFETY: plain COM call on a live device.
        let ctx = unsafe { device.GetImmediateContext() }.expect("GetImmediateContext");
        let ctx: ID3D11DeviceContext1 = ctx.cast().expect("ID3D11DeviceContext1");
        let renderer = Renderer::new(&device);
        let shm = ShmClient::new(&device);
        Self {
            device,
            ctx,
            renderer,
            shm,
            state: DeviceContextState::default(),
            images: Vec::new(),
        }
    }
}

impl Graphics for D3d11Graphics {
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

    /// C++ `OpenXRD3D11Kneeboard::CreateSwapchain`; `None` is C++ `nullptr`.
    fn create_swapchain(
        &mut self,
        next: &Next,
        session: xr::Session,
        size: PixelSize,
    ) -> Option<xr::Swapchain> {
        log("OpenXRD3D11Kneeboard::CreateSwapchain");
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
            xr::SwapchainImageD3D11KHR {
                ty: xr::StructureType::SWAPCHAIN_IMAGE_D3D11_KHR,
                next: ptr::null_mut(),
                texture: ptr::null_mut(),
            };
            count as usize
        ];
        // SAFETY: `images` holds `count` D3D11 image structs.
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
        if images[0].ty != xr::StructureType::SWAPCHAIN_IMAGE_D3D11_KHR {
            log("Swap chain is not a D3D11 swapchain");
            // SAFETY: the swapchain created above.
            unsafe { destroy(swapchain) };
            return None;
        }

        self.images = images[..count as usize]
            .iter()
            .map(|image| {
                // SAFETY: the runtime's live swapchain texture; `cloned` adds our reference.
                let texture = unsafe { ID3D11Texture2D::from_raw_borrowed(&image.texture) }
                    .expect("null swapchain texture")
                    .clone();
                let desc = D3D11_RENDER_TARGET_VIEW_DESC {
                    Format: rtv_format,
                    ViewDimension: D3D11_RTV_DIMENSION_TEXTURE2D,
                    Anonymous: D3D11_RENDER_TARGET_VIEW_DESC_0 {
                        Texture2D: D3D11_TEX2D_RTV { MipSlice: 0 },
                    },
                };
                let mut rtv = None;
                // SAFETY: valid texture, view description and out-pointer.
                unsafe {
                    self.device
                        .CreateRenderTargetView(&texture, Some(&desc), Some(&mut rtv))
                }
                .expect("CreateRenderTargetView");
                SwapchainImage {
                    texture,
                    rtv: rtv.expect("CreateRenderTargetView returned null"),
                }
            })
            .collect();
        Some(swapchain)
    }

    fn release_swapchain_resources(&mut self) {
        self.images.clear();
    }

    /// C++ `OpenXRD3D11Kneeboard::RenderLayers`.
    fn render_layers(
        &mut self,
        image_index: u32,
        size: PixelSize,
        frame: &okb_shm::Frame,
        sprites: &[LayerSprite],
    ) {
        let _state = self.state.scoped(&self.ctx);
        let shm = self.shm.as_mut().expect("no SHM client");
        let mapped = shm.map(frame);
        self.renderer
            .render_layers(&self.images[image_index as usize], size, &mapped, sprites);
    }
}

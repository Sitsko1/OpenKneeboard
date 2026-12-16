//! The Vulkan half of the session kneeboard: C++ `OpenXRVulkanKneeboard`.
#![allow(unsafe_code)]

use std::ptr;

use ash::vk::{self, Handle};
use okb_shm::wire::PixelSize;
use openxr_sys as xr;

use super::{Renderer, ShmClient, SwapchainImage};
use crate::compose::LayerSprite;
use crate::graphics::Graphics;
use crate::swapchain::{create_xr_swapchain, swapchain_formats};
use crate::{Next, failed, log};

/// Fields in reverse C++ member order, so they drop in C++ order.
pub(crate) struct VulkanGraphics {
    shm: Option<ShmClient>,
    /// C++ `mSwapchainResources`.
    swapchain: Option<(xr::Swapchain, Vec<SwapchainImage>, PixelSize)>,
    renderer: Renderer,
}

impl VulkanGraphics {
    /// C++ `OpenXRVulkanKneeboard` constructor.
    ///
    /// # Panics
    /// On `VkResult` failure (C++ `check_vkresult`).
    pub(crate) fn new(
        binding: &xr::GraphicsBindingVulkanKHR,
        get_instance_proc_addr: vk::PFN_vkGetInstanceProcAddr,
        allocator: *const vk::AllocationCallbacks,
    ) -> Self {
        log("OpenXRVulkanKneeboard::OpenXRVulkanKneeboard");
        // SAFETY: the caller checked `binding.device` is non-null; the game
        // keeps its instance and device alive for the session, and
        // `get_instance_proc_addr` is a loader entry point valid for them.
        let (instance, device) = unsafe {
            let instance = ash::Instance::load(
                &ash::StaticFn {
                    get_instance_proc_addr,
                },
                vk::Instance::from_raw(binding.instance as usize as u64),
            );
            let device = ash::Device::load(
                instance.fp_v1_0(),
                vk::Device::from_raw(binding.device as usize as u64),
            );
            (instance, device)
        };
        let physical_device = vk::PhysicalDevice::from_raw(binding.physical_device as usize as u64);
        // SAFETY: the game created the device with this queue.
        let queue =
            unsafe { device.get_device_queue(binding.queue_family_index, binding.queue_index) };
        // SAFETY: the game's allocator, which Vulkan requires to outlive the
        // objects created with it; null is no allocator.
        let allocator = unsafe { allocator.as_ref() };
        let renderer = Renderer::new(
            &instance,
            &device,
            physical_device,
            queue,
            binding.queue_family_index,
            binding.queue_index,
            allocator,
        );
        let shm = ShmClient::new(
            get_instance_proc_addr,
            &instance,
            &device,
            physical_device,
            queue,
            binding.queue_family_index,
            allocator,
        );
        Self {
            shm,
            swapchain: None,
            renderer,
        }
    }

    /// C++ `WaitForAllFences`.
    fn wait_for_all_fences(&self) {
        if let Some((_, images, _)) = &self.swapchain {
            self.renderer.wait_for_all(images);
        }
    }
}

impl Drop for VulkanGraphics {
    /// C++ `~OpenXRVulkanKneeboard`: the renderer and images then drop with no
    /// further wait.
    fn drop(&mut self) {
        // A panic while unwinding aborts the process: skip the work that can
        // panic, leaking or freeing early rather than taking the game down.
        if std::thread::panicking() {
            return;
        }
        self.wait_for_all_fences();
    }
}

impl Graphics for VulkanGraphics {
    fn frame_ready(&mut self, frame: &okb_shm::Frame) -> bool {
        self.shm.as_mut().is_some_and(|shm| shm.fence_ready(frame))
    }
    fn can_redraw(&self, frame: &okb_shm::Frame) -> bool {
        self.shm.as_ref().is_some_and(|shm| shm.can_redraw(frame))
    }
    fn shm_reader(&mut self) -> Option<&mut okb_shm::v2::Reader<Box<dyn FnMut()>>> {
        self.shm.as_mut().map(ShmClient::reader)
    }

    fn on_shm_read(&mut self) {
        if let Some(shm) = self.shm.as_mut() {
            shm.drop_if_session_changed();
        }
    }

    /// C++ `OpenXRVulkanKneeboard::CreateSwapchain`; `None` is C++ `nullptr`.
    /// Where C++ terminates (a swapchain is already active) or asks for a
    /// format the runtime does not list, disables the layer and returns `None`
    /// (R5).
    ///
    /// # Panics
    /// On `VkResult` failure.
    fn create_swapchain(
        &mut self,
        next: &Next,
        session: xr::Session,
        size: PixelSize,
    ) -> Option<xr::Swapchain> {
        if self.swapchain.is_some() {
            crate::disable("Asked to create a second Vulkan swapchain");
            return None;
        }
        // The views are `B8G8R8A8_UNORM`, the SHM texture's format.
        let format = i64::from(vk::Format::B8G8R8A8_SRGB.as_raw());
        if !swapchain_formats(next, session).is_some_and(|f| f.contains(&format)) {
            crate::disable("The runtime does not list VK_FORMAT_B8G8R8A8_SRGB");
            return None;
        }
        let (swapchain, mut count) = create_xr_swapchain(
            next,
            session,
            size,
            format,
            xr::SwapchainUsageFlags::COLOR_ATTACHMENT
                | xr::SwapchainUsageFlags::TRANSFER_DST
                | xr::SwapchainUsageFlags::MUTABLE_FORMAT,
        )?;
        let mut images = vec![
            xr::SwapchainImageVulkanKHR {
                ty: xr::StructureType::SWAPCHAIN_IMAGE_VULKAN_KHR,
                next: ptr::null_mut(),
                image: 0,
            };
            count as usize
        ];
        // SAFETY: `images` holds `count` Vulkan image structs.
        let result = unsafe {
            next.enumerate_swapchain_images
                .expect("xrEnumerateSwapchainImages")(
                swapchain,
                count,
                &mut count,
                images.as_mut_ptr().cast(),
            )
        };
        let destroy = next.destroy_swapchain.expect("xrDestroySwapchain");
        if failed(result) {
            log(&format!(
                "Failed to enumerate images in swapchain: {result:?}"
            ));
            // SAFETY: the swapchain created above.
            unsafe { destroy(swapchain) };
            return None;
        }
        if images[0].ty != xr::StructureType::SWAPCHAIN_IMAGE_VULKAN_KHR {
            log("Swap chain is not a Vulkan swapchain");
            // SAFETY: the swapchain created above.
            unsafe { destroy(swapchain) };
            return None;
        }

        let images: Vec<_> = images[..count as usize]
            .iter()
            .map(|i| vk::Image::from_raw(i.image))
            .collect();
        let images = self.renderer.images_for(&images);
        self.swapchain = Some((swapchain, images, size));
        Some(swapchain)
    }

    /// C++ `OpenXRVulkanKneeboard::ReleaseSwapchainResources`. With no
    /// swapchain active (C++ `fatal`), disables the layer instead (R5).
    ///
    /// # Panics
    /// On `VkResult` failure.
    fn release_swapchain_resources(&mut self) {
        if self.swapchain.is_none() {
            crate::disable("Asked to release an inactive Vulkan swapchain");
            return;
        }
        self.wait_for_all_fences();
        self.swapchain = None;
    }

    /// C++ `~OpenXRVulkanKneeboard` only waits, so this never terminates.
    fn release_on_drop(&mut self) {
        self.wait_for_all_fences();
        self.swapchain = None;
    }

    /// C++ `OpenXRVulkanKneeboard::RenderLayers`.
    fn render_layers(
        &mut self,
        image_index: u32,
        _size: PixelSize,
        frame: &okb_shm::Frame,
        sprites: &[LayerSprite],
    ) {
        // C++ checks the swapchain before mapping the SHM frame.
        let (_, images, size) = self
            .swapchain
            .as_ref()
            .expect("Asked to render to wrong swapchain");
        let shm = self.shm.as_mut().expect("no SHM client");
        let mapped = shm.map(frame);
        self.renderer
            .render_layers(&images[image_index as usize], *size, &mapped, sprites);
    }
}

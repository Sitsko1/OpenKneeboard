//! The rendering half of C++ `OpenXRVulkanKneeboard`
//! (`src/injectables/OpenXRVulkanKneeboard.cpp`).
#![allow(unsafe_code)]

use ash::vk;
use okb_shm::wire::PixelSize;

use super::MappedFrame;
use super::sprite_batch::{SpriteBatch, check};
use crate::compose::LayerSprite;

/// C++ `SwapchainBufferResources`; dropping it destroys the view and fence.
pub struct SwapchainImage {
    /// C++ `mImage`, which C++ never reads either.
    #[cfg_attr(not(test), expect(dead_code, reason = "only tests read it"))]
    pub image: vk::Image,
    view: vk::ImageView,
    pub(super) fence: vk::Fence,
    pub(super) command_buffer: vk::CommandBuffer,
    device: ash::Device,
    allocator: Option<vk::AllocationCallbacks<'static>>,
}

impl Drop for SwapchainImage {
    fn drop(&mut self) {
        let alloc = self.allocator.as_ref();
        // SAFETY: both came from `device` with `alloc` and are destroyed once,
        // in reverse C++ member order; the caller has waited on the fence
        // (`Renderer::wait_for_all`), as C++ does.
        unsafe {
            self.device.destroy_fence(self.fence, alloc);
            self.device.destroy_image_view(self.view, alloc);
        }
    }
}

pub struct Renderer {
    device: ash::Device,
    queue: vk::Queue,
    allocator: Option<vk::AllocationCallbacks<'static>>,
    sprite_batch: SpriteBatch,
    command_pool: vk::CommandPool,
    command_buffers: Vec<vk::CommandBuffer>,
}

impl Renderer {
    /// The rendering half of the C++ `OpenXRVulkanKneeboard` constructor.
    ///
    /// # Panics
    /// On `VkResult` failure (C++ `check_vkresult`).
    pub fn new(
        instance: &ash::Instance,
        device: &ash::Device,
        physical_device: vk::PhysicalDevice,
        queue: vk::Queue,
        queue_family_index: u32,
        queue_index: u32,
        allocator: Option<&vk::AllocationCallbacks>,
    ) -> Self {
        let sprite_batch = SpriteBatch::new(
            instance,
            device,
            physical_device,
            allocator,
            queue_family_index,
            queue_index,
        );
        let info = vk::CommandPoolCreateInfo::default()
            .flags(
                vk::CommandPoolCreateFlags::TRANSIENT
                    | vk::CommandPoolCreateFlags::RESET_COMMAND_BUFFER,
            )
            .queue_family_index(queue_family_index);
        // Quirk kept from C++: the pool ignores the game's allocator.
        // SAFETY: valid create info on a live device.
        let command_pool = check(
            unsafe { device.create_command_pool(&info, None) },
            "vkCreateCommandPool",
        );
        Self {
            device: device.clone(),
            queue,
            // Vulkan reads the callbacks by value; a copy is as good as C++'s pointer.
            allocator: allocator.map(|a| vk::AllocationCallbacks {
                _marker: std::marker::PhantomData,
                ..*a
            }),
            sprite_batch,
            command_pool,
            command_buffers: Vec::new(),
        }
    }

    /// C++ `CreateSwapchain`'s per-image part: grows the command buffers,
    /// never shrinks; one view (`B8G8R8A8_UNORM`) and one signaled fence per image.
    ///
    /// # Panics
    /// On `VkResult` failure.
    pub fn images_for(&mut self, images: &[vk::Image]) -> Vec<SwapchainImage> {
        let (d, alloc) = (&self.device, self.allocator.as_ref());
        // Quirk kept from C++: command buffers grow and never shrink.
        if images.len() > self.command_buffers.len() {
            let info = vk::CommandBufferAllocateInfo::default()
                .command_pool(self.command_pool)
                .command_buffer_count((images.len() - self.command_buffers.len()) as u32);
            // SAFETY: valid allocate info on a live device and pool.
            let more = check(
                unsafe { d.allocate_command_buffers(&info) },
                "vkAllocateCommandBuffers",
            );
            self.command_buffers.extend(more);
        }

        images
            .iter()
            .zip(&self.command_buffers)
            .map(|(&image, &command_buffer)| {
                let view_info = vk::ImageViewCreateInfo::default()
                    .image(image)
                    .view_type(vk::ImageViewType::TYPE_2D)
                    .format(vk::Format::B8G8R8A8_UNORM)
                    .subresource_range(vk::ImageSubresourceRange {
                        aspect_mask: vk::ImageAspectFlags::COLOR,
                        level_count: 1,
                        layer_count: 1,
                        ..Default::default()
                    });
                let fence_info =
                    vk::FenceCreateInfo::default().flags(vk::FenceCreateFlags::SIGNALED);
                // SAFETY: valid create infos on a live device; `image` is a
                // live runtime swapchain image.
                unsafe {
                    SwapchainImage {
                        image,
                        view: check(d.create_image_view(&view_info, alloc), "vkCreateImageView"),
                        fence: check(d.create_fence(&fence_info, alloc), "vkCreateFence"),
                        command_buffer,
                        device: d.clone(),
                        allocator: self.allocator,
                    }
                }
            })
            .collect()
    }

    /// C++ `WaitForAllFences` (`waitAll`, `UINT64_MAX`).
    ///
    /// # Panics
    /// On `VkResult` failure.
    pub fn wait_for_all(&self, images: &[SwapchainImage]) {
        if images.is_empty() {
            return;
        }
        let fences: Vec<_> = images.iter().map(|i| i.fence).collect();
        // SAFETY: live fences from this device.
        check(
            unsafe { self.device.wait_for_fences(&fences, true, u64::MAX) },
            "vkWaitForFences",
        );
    }

    /// C++ `OpenXRVulkanKneeboard::RenderLayers`; `image` MUST be in
    /// `COLOR_ATTACHMENT_OPTIMAL`, and its previous render finished.
    ///
    /// # Panics
    /// On `VkResult` failure, or as `SpriteBatch` does.
    pub fn render_layers(
        &mut self,
        image: &SwapchainImage,
        size: PixelSize,
        frame: &MappedFrame,
        sprites: &[LayerSprite],
    ) {
        let (d, cb) = (&self.device, image.command_buffer);
        let begin = vk::CommandBufferBeginInfo::default()
            .flags(vk::CommandBufferUsageFlags::ONE_TIME_SUBMIT);
        // SAFETY: a command buffer from this device's resettable pool. Quirk
        // kept from C++: nothing waits on the image's fence first; this relies
        // on the runtime handing the image back only after its previous use.
        check(
            unsafe { d.begin_command_buffer(cb, &begin) },
            "vkBeginCommandBuffer",
        );
        let batch = &mut self.sprite_batch;
        batch.begin(cb, image.view, size);
        batch.clear([0.0; 4]);
        // C++ maps the SHM frame here; the caller has already mapped it,
        // which records nothing.
        let tint = frame.config.tint;
        for sprite in sprites {
            batch.draw(
                frame.image_view,
                frame.size,
                &sprite.source_rect,
                &sprite.dest_rect,
                tint.map(|c| c * sprite.opacity),
            );
        }
        batch.end();

        let fences = [image.fence];
        let (waits, values) = ([frame.semaphore], [frame.semaphore_in]);
        let stages = [vk::PipelineStageFlags::ALL_GRAPHICS];
        let cbs = [cb];
        let mut timeline =
            vk::TimelineSemaphoreSubmitInfo::default().wait_semaphore_values(&values);
        let submit = vk::SubmitInfo::default()
            .push_next(&mut timeline)
            .wait_semaphores(&waits)
            .wait_dst_stage_mask(&stages)
            .command_buffers(&cbs);
        // SAFETY: the buffer is recording live objects; the fence, queue and
        // semaphore are live, and the submit's arrays are live locals.
        unsafe {
            check(d.end_command_buffer(cb), "vkEndCommandBuffer");
            check(d.reset_fences(&fences), "vkResetFences");
            check(
                d.queue_submit(self.queue, &[submit], image.fence),
                "vkQueueSubmit",
            );
        }
    }

    #[cfg(test)]
    pub(super) fn command_buffer_count(&self) -> usize {
        self.command_buffers.len()
    }
}

impl Drop for Renderer {
    /// The caller must have waited for in-flight submits first (C++
    /// `~OpenXRVulkanKneeboard` waits on the image fences; Task 4 owns that).
    fn drop(&mut self) {
        // SAFETY: the pool came from `device` without an allocator (as
        // created), and frees its command buffers, which the caller has
        // waited on; C++ destroys it before the sprite batch, as this does
        // before the fields drop.
        unsafe { self.device.destroy_command_pool(self.command_pool, None) };
    }
}

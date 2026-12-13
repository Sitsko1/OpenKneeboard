//! C++ `SHM::Vulkan::Reader` (`src/lib/SHM/Vulkan.cpp`).
#![allow(unsafe_code)]

use std::cell::Cell;
use std::rc::Rc;

use crate::fence_log::FenceLog;
use ash::vk;
use okb_shm::v2::Reader;
use okb_shm::wire::{Config, PixelSize};
use okb_shm::{ConsumerKind, Frame, SWAPCHAIN_LENGTH};

use super::sprite_batch::{check, find_memory_type};

/// C++ `SHM::Vulkan::Frame`; `layers` stay in the [`Frame`].
pub struct MappedFrame<'a> {
    pub config: &'a Config,
    pub image_view: vk::ImageView,
    pub size: PixelSize,
}

/// C++ `FrameVulkanResources`.
#[derive(Default)]
struct CachedResources {
    image_handle: u64,
    memory: Option<vk::DeviceMemory>,
    image: Option<vk::Image>,
    image_view: Option<vk::ImageView>,
    size: PixelSize,
    semaphore_handle: u64,
    semaphore: Option<vk::Semaphore>,
}

pub struct ShmClient {
    reader: Reader<Box<dyn FnMut()>>,
    /// Set by the reader's session callback; [`ShmClient::drop_if_session_changed`]
    /// then drops the cache (C++ `OnSessionChanged`: `DropResources()`).
    pub(super) session_changed: Rc<Cell<bool>>,
    instance: ash::Instance,
    device: ash::Device,
    physical_device: vk::PhysicalDevice,
    queue: vk::Queue,
    queue_family_index: u32,
    allocator: Option<vk::AllocationCallbacks<'static>>,
    memory_requirements2: ash::khr::get_memory_requirements2::Device,
    external_memory: ash::khr::external_memory_win32::Device,
    bind_memory2: ash::khr::bind_memory2::Device,
    external_semaphore: ash::khr::external_semaphore_win32::Device,
    timeline: ash::khr::timeline_semaphore::Device,
    frames: [CachedResources; SWAPCHAIN_LENGTH],
    pub(super) fence_log: FenceLog,
}

/// C++ `GetGPULuid`.
///
/// Loads `vkGetPhysicalDeviceProperties2KHR` through `get_instance_proc_addr`:
/// the layer's instance hook always enables its extension, while the core
/// 1.1 name may be missing on an `apiVersion` 1.0 instance.
fn gpu_luid(
    get_instance_proc_addr: vk::PFN_vkGetInstanceProcAddr,
    instance: &ash::Instance,
    physical_device: vk::PhysicalDevice,
) -> u64 {
    // SAFETY: `get_instance_proc_addr` is the game's loader entry point, valid
    // for `instance`.
    let entry = unsafe {
        ash::Entry::from_static_fn(ash::StaticFn {
            get_instance_proc_addr,
        })
    };
    let properties2 = ash::khr::get_physical_device_properties2::Instance::new(&entry, instance);
    let mut id = vk::PhysicalDeviceIDProperties::default();
    let mut properties = vk::PhysicalDeviceProperties2::default().push_next(&mut id);
    // SAFETY: plain query on a live instance; `properties` chains a live local.
    unsafe { properties2.get_physical_device_properties2(physical_device, &mut properties) };
    if id.device_luid_valid == vk::FALSE {
        return u64::MAX;
    }
    u64::from_ne_bytes(id.device_luid)
}

impl ShmClient {
    /// `None` where the SHM reader can't be opened. `device` must have the
    /// extensions and features that `xrCreateVulkanDeviceKHR` adds.
    pub fn new(
        get_instance_proc_addr: vk::PFN_vkGetInstanceProcAddr,
        instance: &ash::Instance,
        device: &ash::Device,
        physical_device: vk::PhysicalDevice,
        queue: vk::Queue,
        queue_family_index: u32,
        allocator: Option<&vk::AllocationCallbacks>,
    ) -> Option<Self> {
        let session_changed = Rc::new(Cell::new(false));
        let flag = session_changed.clone();
        let reader = Reader::new(
            &crate::identity::shm_names(),
            ConsumerKind::OpenXrVulkan2,
            gpu_luid(get_instance_proc_addr, instance, physical_device),
            Box::new(move || flag.set(true)) as Box<dyn FnMut()>,
        )?;
        Some(Self {
            reader,
            session_changed,
            instance: instance.clone(),
            device: device.clone(),
            physical_device,
            queue,
            queue_family_index,
            // Vulkan reads the callbacks by value; a copy is as good as C++'s pointer.
            allocator: allocator.map(|a| vk::AllocationCallbacks {
                _marker: std::marker::PhantomData,
                ..*a
            }),
            memory_requirements2: ash::khr::get_memory_requirements2::Device::new(instance, device),
            external_memory: ash::khr::external_memory_win32::Device::new(instance, device),
            bind_memory2: ash::khr::bind_memory2::Device::new(instance, device),
            external_semaphore: ash::khr::external_semaphore_win32::Device::new(instance, device),
            timeline: ash::khr::timeline_semaphore::Device::new(instance, device),
            frames: Default::default(),
            fence_log: FenceLog::default(),
        })
    }

    pub fn reader(&mut self) -> &mut Reader<Box<dyn FnMut()>> {
        &mut self.reader
    }

    /// C++ `SHM::Vulkan::Reader::Map`.
    ///
    /// # Panics
    /// On `VkResult` failure, if no imported memory type is device-local
    /// (C++ `fatal()`), or an `index` past the swapchain (C++ `.at()`).
    pub fn map<'a>(&'a mut self, frame: &'a Frame) -> MappedFrame<'a> {
        // A no-op when the caller already called it after `maybe_get`.
        self.drop_if_session_changed();
        let index = usize::from(frame.index);
        let (d, alloc) = (&self.device, self.allocator.as_ref());
        let vk = &mut self.frames[index];
        if vk.image_handle != frame.texture {
            vk.image_handle = frame.texture;
            // SAFETY: both came from `d` with `alloc`; the caller has finished
            // the GPU work using them, as C++ requires.
            unsafe {
                // Quirk kept from C++: the image goes before its view, and the
                // memory stays until a new allocation replaces it.
                if let Some(image) = vk.image.take() {
                    d.destroy_image(image, alloc);
                }
                if let Some(view) = vk.image_view.take() {
                    d.destroy_image_view(view, alloc);
                }
            }
            vk.size = PixelSize::default();
        }
        if vk.image.is_none() {
            // Quirk kept from C++: the size is the frame's config, not
            // queried from the texture.
            vk.size = frame.config.texture_size;
            let (size, handle, mut memory) = (vk.size, vk.image_handle, vk.memory.take());
            let image = self.import_image(size, handle, &mut memory);
            let vk = &mut self.frames[index];
            vk.memory = memory;
            vk.image = Some(image);
        }
        let (d, alloc) = (&self.device, self.allocator.as_ref());
        let vk = &mut self.frames[index];
        let image = vk.image.expect("imported above");
        let image_view = *vk.image_view.get_or_insert_with(|| {
            let info = vk::ImageViewCreateInfo::default()
                .image(image)
                .view_type(vk::ImageViewType::TYPE_2D)
                .format(vk::Format::B8G8R8A8_UNORM)
                .subresource_range(vk::ImageSubresourceRange {
                    aspect_mask: vk::ImageAspectFlags::COLOR,
                    level_count: 1,
                    layer_count: 1,
                    ..Default::default()
                });
            // SAFETY: a live image from `d`.
            check(
                unsafe { d.create_image_view(&info, alloc) },
                "vkCreateImageView",
            )
        });

        let vk = &self.frames[index];

        MappedFrame {
            config: &frame.config,
            image_view,
            size: vk.size,
        }
    }

    /// Imports and caches the frame's timeline semaphore and polls it; never
    /// waits. `false` if it can't be imported or `fence_in` is negative.
    pub fn fence_ready(&mut self, frame: &Frame) -> bool {
        self.drop_if_session_changed();
        let index = usize::from(frame.index);
        if self.frames[index].semaphore_handle != frame.fence {
            let vk = &mut self.frames[index];
            vk.semaphore_handle = frame.fence;
            if let Some(semaphore) = vk.semaphore.take() {
                // SAFETY: from this device with this allocator; never queued
                // on, so no GPU work uses it.
                unsafe {
                    self.device
                        .destroy_semaphore(semaphore, self.allocator.as_ref());
                }
            }
        }
        if self.frames[index].semaphore.is_none() {
            match self.import_semaphore(frame.fence) {
                Ok(semaphore) => self.frames[index].semaphore = Some(semaphore),
                Err(e) => self
                    .fence_log
                    .once("Vulkan", frame, "semaphore import failed", e),
            }
        }
        let Some(semaphore) = self.frames[index].semaphore else {
            return false;
        };
        let Ok(v) = u64::try_from(frame.fence_in) else {
            return false;
        };
        // SAFETY: plain query on a live timeline semaphore.
        match unsafe { self.timeline.get_semaphore_counter_value(semaphore) } {
            Ok(counter) => counter >= v,
            Err(e) => {
                self.fence_log
                    .once("Vulkan", frame, "semaphore counter query failed", e);
                false
            }
        }
    }

    /// `true` only if the image and semaphore cached for `frame.index` are
    /// still the ones `frame` names, so it can be drawn again.
    pub fn can_redraw(&self, frame: &Frame) -> bool {
        let vk = &self.frames[usize::from(frame.index)];
        vk.image.is_some()
            && vk.image_handle == frame.texture
            && vk.semaphore.is_some()
            && vk.semaphore_handle == frame.fence
    }

    /// The `UNDEFINED` image over the feeder's D3D11 texture `handle`, bound
    /// to a dedicated import allocation that replaces `memory`.
    fn import_image(
        &self,
        size: PixelSize,
        handle: u64,
        memory: &mut Option<vk::DeviceMemory>,
    ) -> vk::Image {
        let (d, alloc) = (&self.device, self.allocator.as_ref());
        let handle_type = vk::ExternalMemoryHandleTypeFlags::D3D11_TEXTURE;
        let mut external = vk::ExternalMemoryImageCreateInfo::default().handle_types(handle_type);
        let families = [self.queue_family_index];
        // Quirk kept from C++: created `UNDEFINED` and later sampled as
        // `SHADER_READ_ONLY_OPTIMAL`, with no layout transition.
        let info = vk::ImageCreateInfo::default()
            .push_next(&mut external)
            .flags(vk::ImageCreateFlags::MUTABLE_FORMAT)
            .image_type(vk::ImageType::TYPE_2D)
            .format(vk::Format::B8G8R8A8_UNORM)
            .extent(vk::Extent3D {
                width: size.width,
                height: size.height,
                depth: 1,
            })
            .mip_levels(1)
            .array_layers(1)
            .samples(vk::SampleCountFlags::TYPE_1)
            .tiling(vk::ImageTiling::OPTIMAL)
            .usage(vk::ImageUsageFlags::SAMPLED)
            .sharing_mode(vk::SharingMode::EXCLUSIVE)
            .queue_family_indices(&families)
            .initial_layout(vk::ImageLayout::UNDEFINED);
        // SAFETY: `info` and its chain point at live locals; the reader owns
        // `handle` until the next session change, which clears this cache
        // before it is used again; every object comes from `d` with `alloc`.
        unsafe {
            let image = check(d.create_image(&info, alloc), "vkCreateImage");

            let mut requirements = vk::MemoryRequirements2::default();
            self.memory_requirements2.get_image_memory_requirements2(
                &vk::ImageMemoryRequirementsInfo2::default().image(image),
                &mut requirements,
            );
            let mut handle_properties = vk::MemoryWin32HandlePropertiesKHR::default();
            check(
                self.external_memory.get_memory_win32_handle_properties(
                    handle_type,
                    handle as vk::HANDLE,
                    &mut handle_properties,
                ),
                "vkGetMemoryWin32HandlePropertiesKHR",
            );
            let memory_properties = self
                .instance
                .get_physical_device_memory_properties(self.physical_device);
            let Some(memory_type) = find_memory_type(
                &memory_properties,
                handle_properties.memory_type_bits,
                vk::MemoryPropertyFlags::DEVICE_LOCAL,
            ) else {
                panic!("Unable to find suitable memoryType");
            };

            let mut import = vk::ImportMemoryWin32HandleInfoKHR::default()
                .handle_type(handle_type)
                .handle(handle as vk::HANDLE);
            let mut dedicated = vk::MemoryDedicatedAllocateInfo::default().image(image);
            let allocate = vk::MemoryAllocateInfo::default()
                .push_next(&mut import)
                .push_next(&mut dedicated)
                .allocation_size(requirements.memory_requirements.size)
                .memory_type_index(memory_type);
            let new_memory = check(d.allocate_memory(&allocate, alloc), "vkAllocateMemory");
            if let Some(old) = memory.replace(new_memory) {
                d.free_memory(old, alloc);
            }

            let bind = [vk::BindImageMemoryInfo::default()
                .image(image)
                .memory(new_memory)];
            check(
                (self.bind_memory2.fp().bind_image_memory2_khr)(
                    d.handle(),
                    bind.len() as u32,
                    bind.as_ptr(),
                )
                .result(),
                "vkBindImageMemory2KHR",
            );
            image
        }
    }

    /// A timeline semaphore over the feeder's D3D11 fence `handle`; `None`
    /// if the import fails.
    fn import_semaphore(&self, handle: u64) -> Result<vk::Semaphore, vk::Result> {
        let (d, alloc) = (&self.device, self.allocator.as_ref());
        let mut timeline =
            vk::SemaphoreTypeCreateInfo::default().semaphore_type(vk::SemaphoreType::TIMELINE);
        // SAFETY: valid create info on a live device; the reader owns
        // `handle` as for the image.
        unsafe {
            let semaphore = check(
                d.create_semaphore(
                    &vk::SemaphoreCreateInfo::default().push_next(&mut timeline),
                    alloc,
                ),
                "vkCreateSemaphore",
            );
            let imported = self.external_semaphore.import_semaphore_win32_handle(
                &vk::ImportSemaphoreWin32HandleInfoKHR::default()
                    .semaphore(semaphore)
                    .handle_type(vk::ExternalSemaphoreHandleTypeFlags::D3D11_FENCE)
                    .handle(handle as vk::HANDLE),
            );
            if let Err(e) = imported {
                d.destroy_semaphore(semaphore, alloc);
                return Err(e);
            }
            Ok(semaphore)
        }
    }

    /// C++ `OnSessionChanged`: `DropResources` if the reader saw a new SHM
    /// session. Call it right after `maybe_get`, as C++ runs it inside
    /// `MaybeGet`: it waits for the game's queue to idle, which must happen
    /// before a runtime swapchain image is acquired, not while one is held.
    pub fn drop_if_session_changed(&mut self) {
        if self.session_changed.replace(false) {
            self.drop_resources();
        }
    }

    /// C++ `DropResources`: `vkQueueWaitIdle`, then `mFrames = {}`.
    fn drop_resources(&mut self) {
        let (d, alloc) = (&self.device, self.allocator.as_ref());
        // SAFETY: a live queue; after the wait nothing uses the cached
        // objects, which came from `d` with `alloc` and are destroyed once,
        // in C++'s member-wise move-assignment order.
        unsafe {
            // C++ ignores the result.
            let _ = d.queue_wait_idle(self.queue);
            for vk in std::mem::take(&mut self.frames) {
                if let Some(memory) = vk.memory {
                    d.free_memory(memory, alloc);
                }
                if let Some(image) = vk.image {
                    d.destroy_image(image, alloc);
                }
                if let Some(view) = vk.image_view {
                    d.destroy_image_view(view, alloc);
                }
                if let Some(semaphore) = vk.semaphore {
                    d.destroy_semaphore(semaphore, alloc);
                }
            }
        }
    }

    /// Whether frame `index` holds an imported image.
    #[cfg(test)]
    pub(super) fn is_cached(&self, index: usize) -> bool {
        self.frames[index].image.is_some()
    }
}

impl Drop for ShmClient {
    fn drop(&mut self) {
        self.drop_resources();
    }
}

//! Vulkan boundary tests on a real device, through `vulkan-1.dll` loaded at
//! runtime (the layer itself never links the loader). Each test skips with a
//! message when there is no loader or no device with the required extensions.
#![allow(unsafe_code)]

use std::cell::RefCell;
use std::ffi::{CString, c_char};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::sync::atomic::Ordering;
use std::time::{Duration, Instant};

use ash::vk::{self, Handle};
use okb_shm::wire::{Origin, PixelPoint, PixelRect, PixelSize};
use openxr_sys as xr;
use windows::Win32::Foundation::{HMODULE, LUID};
use windows::Win32::Graphics::Direct3D::D3D_DRIVER_TYPE_UNKNOWN;
use windows::Win32::Graphics::Direct3D11::{
    D3D11_CREATE_DEVICE_FLAG, D3D11_SDK_VERSION, D3D11CreateDevice, ID3D11Device,
    ID3D11DeviceContext, ID3D11DeviceContext4,
};
use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIAdapter, IDXGIFactory4};
use windows::core::Interface;
use windows_sys::Win32::System::LibraryLoader::{GetProcAddress, LoadLibraryW};

use super::create_info::{
    SHM_DEVICE_EXTENSIONS, SHM_INSTANCE_EXTENSIONS, SPRITE_BATCH_DEVICE_EXTENSIONS,
    SPRITE_BATCH_INSTANCE_EXTENSIONS, merged_extensions,
};
use super::sprite_batch::SpriteBatch;
use super::{MappedFrame, Renderer, ShmClient, SwapchainImage, VulkanGraphics};
use crate::Next;
use crate::compose::LayerSprite;
use crate::d3d11::tests::{Shared, frame as shared_frame, shared};
use crate::graphics::Graphics;
use crate::test_support::{CALLS, FAKE_INSTANCE, fake_get_instance_proc_addr, setup};

/// Four bytes per texel, in the image's (BGRA) memory order.
type Texel = [u8; 4];

const FORMAT: vk::Format = vk::Format::B8G8R8A8_UNORM;
const TARGET: PixelSize = PixelSize {
    width: 8,
    height: 8,
};
const SOURCE_SIZE: PixelSize = PixelSize {
    width: 4,
    height: 4,
};

/// A Vulkan object the test device destroys when it goes.
enum Owned {
    Buffer(vk::Buffer),
    Image(vk::Image),
    View(vk::ImageView),
    Memory(vk::DeviceMemory),
}

/// An instance and device with the layer's merged extension lists.
pub(crate) struct TestDevice {
    pub(crate) get_instance_proc_addr: vk::PFN_vkGetInstanceProcAddr,
    pub(crate) instance: ash::Instance,
    pub(crate) physical_device: vk::PhysicalDevice,
    pub(crate) device: ash::Device,
    pub(crate) queue_family_index: u32,
    pub(crate) queue: vk::Queue,
    pool: vk::CommandPool,
    owned: RefCell<Vec<Owned>>,
}

fn skip(why: &str) -> Option<TestDevice> {
    eprintln!("SKIPPED: {why}");
    None
}

fn names(list: &[CString]) -> Vec<*const c_char> {
    list.iter().map(|s| s.as_ptr()).collect()
}

/// Whether `available` lists every name in `required`.
fn supports(available: &[vk::ExtensionProperties], required: &[CString]) -> bool {
    required.iter().all(|name| {
        available
            .iter()
            .any(|p| p.extension_name_as_c_str() == Ok(name.as_c_str()))
    })
}

/// The test device, or `None` (with a message) if this machine has none.
pub(crate) fn test_device() -> Option<TestDevice> {
    let dll: Vec<u16> = "vulkan-1.dll\0".encode_utf16().collect();
    // SAFETY: a NUL-terminated wide string; the module is never freed, so the
    // function pointer below stays valid for the process.
    let module = unsafe { LoadLibraryW(dll.as_ptr()) };
    if module.is_null() {
        return skip("vulkan-1.dll not found");
    }
    // SAFETY: a live module and a NUL-terminated name.
    let Some(gipa) = (unsafe { GetProcAddress(module, c"vkGetInstanceProcAddr".as_ptr().cast()) })
    else {
        return skip("vulkan-1.dll has no vkGetInstanceProcAddr");
    };
    // SAFETY: `vkGetInstanceProcAddr` has this signature; the loader is kept
    // loaded for the process.
    let get_instance_proc_addr = unsafe {
        std::mem::transmute::<unsafe extern "system" fn() -> isize, vk::PFN_vkGetInstanceProcAddr>(
            gipa,
        )
    };
    // SAFETY: as above.
    let entry = unsafe {
        ash::Entry::from_static_fn(ash::StaticFn {
            get_instance_proc_addr,
        })
    };

    let instance_extensions = merged_extensions(
        &[],
        &[SPRITE_BATCH_INSTANCE_EXTENSIONS, SHM_INSTANCE_EXTENSIONS],
    );
    // SAFETY: plain query on a loaded entry.
    let Ok(available) = (unsafe { entry.enumerate_instance_extension_properties(None) }) else {
        return skip("the Vulkan loader cannot list its instance extensions");
    };
    if !supports(&available, &instance_extensions) {
        return skip("the Vulkan loader lacks the required instance extensions");
    }
    let app = vk::ApplicationInfo::default().api_version(vk::API_VERSION_1_1);
    let instance_names = names(&instance_extensions);
    let info = vk::InstanceCreateInfo::default()
        .application_info(&app)
        .enabled_extension_names(&instance_names);
    // SAFETY: `info` points at live locals.
    let Ok(instance) = (unsafe { entry.create_instance(&info, None) }) else {
        return skip("vkCreateInstance failed");
    };

    let device_extensions = merged_extensions(
        &[],
        &[SPRITE_BATCH_DEVICE_EXTENSIONS, SHM_DEVICE_EXTENSIONS],
    );
    // SAFETY: plain queries on a live instance.
    let found = unsafe { instance.enumerate_physical_devices() }
        .unwrap_or_default()
        .into_iter()
        .find_map(|pd| {
            // SAFETY: plain query on a live instance and physical device.
            let exts = unsafe { instance.enumerate_device_extension_properties(pd) }.ok()?;
            if !supports(&exts, &device_extensions) {
                return None;
            }
            // SAFETY: as above.
            let families = unsafe { instance.get_physical_device_queue_family_properties(pd) };
            let family = families
                .iter()
                .position(|f| f.queue_flags.contains(vk::QueueFlags::GRAPHICS))?;
            Some((pd, family as u32))
        });
    let Some((physical_device, queue_family_index)) = found else {
        // SAFETY: nothing was created from the instance.
        unsafe { instance.destroy_instance(None) };
        return skip("no Vulkan device supports the required extensions");
    };

    // The features the layer's `xrCreateVulkanDeviceKHR` hook enables.
    let mut descriptor_indexing = vk::PhysicalDeviceDescriptorIndexingFeatures::default()
        .descriptor_binding_partially_bound(true)
        .shader_sampled_image_array_non_uniform_indexing(true)
        .runtime_descriptor_array(true);
    let mut dynamic_rendering =
        vk::PhysicalDeviceDynamicRenderingFeatures::default().dynamic_rendering(true);
    let mut timeline =
        vk::PhysicalDeviceTimelineSemaphoreFeatures::default().timeline_semaphore(true);
    let priorities = [1.0];
    let queues = [vk::DeviceQueueCreateInfo::default()
        .queue_family_index(queue_family_index)
        .queue_priorities(&priorities)];
    let device_names = names(&device_extensions);
    let info = vk::DeviceCreateInfo::default()
        .queue_create_infos(&queues)
        .enabled_extension_names(&device_names)
        .push_next(&mut descriptor_indexing)
        .push_next(&mut dynamic_rendering)
        .push_next(&mut timeline);
    // SAFETY: `info` and its chain point at live locals; the queue and pool
    // come from the device just created.
    unsafe {
        let device = instance
            .create_device(physical_device, &info, None)
            .expect("vkCreateDevice");
        let queue = device.get_device_queue(queue_family_index, 0);
        let pool = device
            .create_command_pool(
                &vk::CommandPoolCreateInfo::default().queue_family_index(queue_family_index),
                None,
            )
            .expect("vkCreateCommandPool");
        Some(TestDevice {
            get_instance_proc_addr,
            instance,
            physical_device,
            device,
            queue_family_index,
            queue,
            pool,
            owned: RefCell::new(Vec::new()),
        })
    }
}

impl Drop for TestDevice {
    fn drop(&mut self) {
        // SAFETY: the queue is idle before anything is destroyed; every
        // owned object came from this device.
        unsafe {
            let _ = self.device.device_wait_idle();
            for owned in self.owned.take().into_iter().rev() {
                match owned {
                    Owned::Buffer(b) => self.device.destroy_buffer(b, None),
                    Owned::Image(i) => self.device.destroy_image(i, None),
                    Owned::View(v) => self.device.destroy_image_view(v, None),
                    Owned::Memory(m) => self.device.free_memory(m, None),
                }
            }
            self.device.destroy_command_pool(self.pool, None);
            self.device.destroy_device(None);
            self.instance.destroy_instance(None);
        }
    }
}

impl TestDevice {
    fn batch(&self) -> SpriteBatch {
        SpriteBatch::new(
            &self.instance,
            &self.device,
            self.physical_device,
            None,
            self.queue_family_index,
            0,
        )
    }

    /// Memory for `requirements` with all of `flags`.
    fn memory(
        &self,
        requirements: vk::MemoryRequirements,
        flags: vk::MemoryPropertyFlags,
    ) -> vk::DeviceMemory {
        // SAFETY: plain query on a live instance.
        let props = unsafe {
            self.instance
                .get_physical_device_memory_properties(self.physical_device)
        };
        let index = (0..props.memory_type_count)
            .find(|&i| {
                requirements.memory_type_bits & (1 << i) != 0
                    && props.memory_types[i as usize]
                        .property_flags
                        .contains(flags)
            })
            .expect("memory type");
        // SAFETY: valid allocation info on a live device.
        let memory = unsafe {
            self.device.allocate_memory(
                &vk::MemoryAllocateInfo::default()
                    .allocation_size(requirements.size)
                    .memory_type_index(index),
                None,
            )
        }
        .expect("vkAllocateMemory");
        self.owned.borrow_mut().push(Owned::Memory(memory));
        memory
    }

    /// A host-visible, coherent buffer of `bytes`, and its mapping.
    fn host_buffer(&self, bytes: u64, usage: vk::BufferUsageFlags) -> (vk::Buffer, *mut u8) {
        // SAFETY: valid create info; the memory is bound once and mapped for
        // the device's lifetime.
        unsafe {
            let buffer = self
                .device
                .create_buffer(
                    &vk::BufferCreateInfo::default().size(bytes).usage(usage),
                    None,
                )
                .expect("vkCreateBuffer");
            self.owned.borrow_mut().push(Owned::Buffer(buffer));
            let memory = self.memory(
                self.device.get_buffer_memory_requirements(buffer),
                vk::MemoryPropertyFlags::HOST_VISIBLE | vk::MemoryPropertyFlags::HOST_COHERENT,
            );
            self.device
                .bind_buffer_memory(buffer, memory, 0)
                .expect("vkBindBufferMemory");
            let data = self
                .device
                .map_memory(memory, 0, vk::WHOLE_SIZE, vk::MemoryMapFlags::empty())
                .expect("vkMapMemory");
            (buffer, data.cast())
        }
    }

    /// A square `FORMAT` image with device-local memory.
    fn image(&self, size: u32, usage: vk::ImageUsageFlags) -> vk::Image {
        let info = vk::ImageCreateInfo::default()
            .image_type(vk::ImageType::TYPE_2D)
            .format(FORMAT)
            .extent(vk::Extent3D {
                width: size,
                height: size,
                depth: 1,
            })
            .mip_levels(1)
            .array_layers(1)
            .samples(vk::SampleCountFlags::TYPE_1)
            .tiling(vk::ImageTiling::OPTIMAL)
            .usage(usage);
        // SAFETY: valid create info; the memory is bound once.
        unsafe {
            let image = self
                .device
                .create_image(&info, None)
                .expect("vkCreateImage");
            self.owned.borrow_mut().push(Owned::Image(image));
            let memory = self.memory(
                self.device.get_image_memory_requirements(image),
                vk::MemoryPropertyFlags::DEVICE_LOCAL,
            );
            self.device
                .bind_image_memory(image, memory, 0)
                .expect("vkBindImageMemory");
            image
        }
    }

    fn view(&self, image: vk::Image) -> vk::ImageView {
        let info = vk::ImageViewCreateInfo::default()
            .image(image)
            .view_type(vk::ImageViewType::TYPE_2D)
            .format(FORMAT)
            .subresource_range(COLOR);
        // SAFETY: a live image.
        let view =
            unsafe { self.device.create_image_view(&info, None) }.expect("vkCreateImageView");
        self.owned.borrow_mut().push(Owned::View(view));
        view
    }

    fn barrier(
        &self,
        cb: vk::CommandBuffer,
        image: vk::Image,
        from: vk::ImageLayout,
        to: vk::ImageLayout,
    ) {
        let barrier = vk::ImageMemoryBarrier::default()
            .src_access_mask(vk::AccessFlags::MEMORY_WRITE)
            .dst_access_mask(vk::AccessFlags::MEMORY_READ | vk::AccessFlags::MEMORY_WRITE)
            .old_layout(from)
            .new_layout(to)
            .src_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
            .dst_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
            .image(image)
            .subresource_range(COLOR);
        // SAFETY: a recording command buffer and a live image.
        unsafe {
            self.device.cmd_pipeline_barrier(
                cb,
                vk::PipelineStageFlags::ALL_COMMANDS,
                vk::PipelineStageFlags::ALL_COMMANDS,
                vk::DependencyFlags::empty(),
                &[],
                &[],
                &[barrier],
            );
        }
    }
}

const COLOR: vk::ImageSubresourceRange = vk::ImageSubresourceRange {
    aspect_mask: vk::ImageAspectFlags::COLOR,
    base_mip_level: 0,
    level_count: 1,
    base_array_layer: 0,
    layer_count: 1,
};

fn copy_region(size: u32) -> vk::BufferImageCopy {
    vk::BufferImageCopy::default()
        .image_subresource(vk::ImageSubresourceLayers {
            aspect_mask: vk::ImageAspectFlags::COLOR,
            mip_level: 0,
            base_array_layer: 0,
            layer_count: 1,
        })
        .image_extent(vk::Extent3D {
            width: size,
            height: size,
            depth: 1,
        })
}

/// A recording command buffer that has uploaded a 4×4 source (in
/// `SHADER_READ_ONLY_OPTIMAL`) and filled an 8×8 target with opaque white (in
/// `COLOR_ATTACHMENT_OPTIMAL`, as `SpriteBatch::begin` requires).
struct Frame<'a> {
    dev: &'a TestDevice,
    cb: vk::CommandBuffer,
    source: vk::Image,
    target: vk::Image,
    target_view: vk::ImageView,
}

fn frame<'a>(dev: &'a TestDevice, texels: &[Texel; 16]) -> Frame<'a> {
    let d = &dev.device;
    // SAFETY: a fresh primary command buffer from the device's pool.
    let cb = unsafe {
        let cb = d
            .allocate_command_buffers(
                &vk::CommandBufferAllocateInfo::default()
                    .command_pool(dev.pool)
                    .command_buffer_count(1),
            )
            .expect("vkAllocateCommandBuffers")[0];
        d.begin_command_buffer(cb, &vk::CommandBufferBeginInfo::default())
            .expect("vkBeginCommandBuffer");
        cb
    };

    let (staging, data) = dev.host_buffer(64, vk::BufferUsageFlags::TRANSFER_SRC);
    // SAFETY: the mapping holds 64 bytes, the size of `texels`.
    unsafe { std::ptr::copy_nonoverlapping(texels.as_ptr().cast::<u8>(), data, 64) };
    let source = dev.image(
        SOURCE_SIZE.width,
        vk::ImageUsageFlags::SAMPLED | vk::ImageUsageFlags::TRANSFER_DST,
    );
    dev.barrier(
        cb,
        source,
        vk::ImageLayout::UNDEFINED,
        vk::ImageLayout::TRANSFER_DST_OPTIMAL,
    );
    // SAFETY: recording command buffer; live buffer and image in the stated layout.
    unsafe {
        d.cmd_copy_buffer_to_image(
            cb,
            staging,
            source,
            vk::ImageLayout::TRANSFER_DST_OPTIMAL,
            &[copy_region(SOURCE_SIZE.width)],
        );
    }
    dev.barrier(
        cb,
        source,
        vk::ImageLayout::TRANSFER_DST_OPTIMAL,
        vk::ImageLayout::SHADER_READ_ONLY_OPTIMAL,
    );

    let target = dev.image(
        TARGET.width,
        vk::ImageUsageFlags::COLOR_ATTACHMENT
            | vk::ImageUsageFlags::TRANSFER_SRC
            | vk::ImageUsageFlags::TRANSFER_DST,
    );
    dev.barrier(
        cb,
        target,
        vk::ImageLayout::UNDEFINED,
        vk::ImageLayout::TRANSFER_DST_OPTIMAL,
    );
    // Pre-fill, so the tests prove the batch clears.
    // SAFETY: recording command buffer; live image in the stated layout.
    unsafe {
        d.cmd_clear_color_image(
            cb,
            target,
            vk::ImageLayout::TRANSFER_DST_OPTIMAL,
            &vk::ClearColorValue { float32: [1.0; 4] },
            &[COLOR],
        );
    }
    dev.barrier(
        cb,
        target,
        vk::ImageLayout::TRANSFER_DST_OPTIMAL,
        vk::ImageLayout::COLOR_ATTACHMENT_OPTIMAL,
    );
    Frame {
        dev,
        cb,
        source,
        target,
        target_view: dev.view(target),
    }
}

impl Frame<'_> {
    /// A new view of the source; each one is a distinct batch source.
    fn source_view(&self) -> vk::ImageView {
        self.dev.view(self.source)
    }

    /// Reads the target back, submits, waits for the GPU and returns the texels.
    fn finish(self) -> Vec<Texel> {
        let (dev, d) = (self.dev, &self.dev.device);
        let bytes = u64::from(TARGET.width * TARGET.height * 4);
        let (readback, data) = dev.host_buffer(bytes, vk::BufferUsageFlags::TRANSFER_DST);
        dev.barrier(
            self.cb,
            self.target,
            vk::ImageLayout::COLOR_ATTACHMENT_OPTIMAL,
            vk::ImageLayout::TRANSFER_SRC_OPTIMAL,
        );
        // SAFETY: recording command buffer; live objects; the queue is idle
        // before the mapping is read, and it holds `bytes` bytes.
        unsafe {
            d.cmd_copy_image_to_buffer(
                self.cb,
                self.target,
                vk::ImageLayout::TRANSFER_SRC_OPTIMAL,
                readback,
                &[copy_region(TARGET.width)],
            );
            d.end_command_buffer(self.cb).expect("vkEndCommandBuffer");
            let cbs = [self.cb];
            d.queue_submit(
                dev.queue,
                &[vk::SubmitInfo::default().command_buffers(&cbs)],
                vk::Fence::null(),
            )
            .expect("vkQueueSubmit");
            d.queue_wait_idle(dev.queue).expect("vkQueueWaitIdle");
            std::slice::from_raw_parts(
                data.cast::<Texel>(),
                (TARGET.width * TARGET.height) as usize,
            )
            .to_vec()
        }
    }
}

fn rect(x: u32, y: u32, width: u32, height: u32) -> PixelRect {
    PixelRect {
        offset: PixelPoint { x, y },
        size: PixelSize { width, height },
        origin: Origin::TOP_LEFT,
    }
}

/// Renders `(source_rect, dest_rect, tint)` sprites from a 4×4 `texels`
/// source into a cleared 8×8 target; returns its texels, or `None` if the
/// test is skipped. Each sprite gets its own view of the source (a distinct
/// batch source, as each D3D12 sprite gets its own SRV) unless
/// `shared_view`.
fn render_with(
    texels: &[Texel; 16],
    sprites: &[(PixelRect, PixelRect, [f32; 4])],
    shared_view: bool,
) -> Option<Vec<Texel>> {
    let dev = test_device()?;
    let frame = frame(&dev, texels);
    let shared = frame.source_view();
    let mut batch = dev.batch();
    batch.begin(frame.cb, frame.target_view, TARGET);
    batch.clear([0.0; 4]);
    for (source_rect, dest_rect, tint) in sprites {
        let source = if shared_view {
            shared
        } else {
            frame.source_view()
        };
        batch.draw(source, SOURCE_SIZE, source_rect, dest_rect, *tint);
    }
    batch.end();
    Some(frame.finish())
}

fn render(
    texels: &[Texel; 16],
    sprites: &[(PixelRect, PixelRect, [f32; 4])],
) -> Option<Vec<Texel>> {
    render_with(texels, sprites, false)
}

fn assert_near(actual: Texel, expected: Texel, at: (usize, usize)) {
    assert!(
        actual
            .iter()
            .zip(expected)
            .all(|(&a, e)| a.abs_diff(e) <= 1),
        "at {at:?}: {actual:?} != {expected:?} (±1)"
    );
}

const GRADIENT: [Texel; 16] = {
    let mut texels = [[0; 4]; 16];
    let mut i = 0;
    while i < 16 {
        texels[i] = [i as u8 * 16, 255 - i as u8 * 8, 7 * i as u8, 255];
        i += 1;
    }
    texels
};

#[test]
fn sprite_copies_source_rect_to_dest_rect() {
    let Some(out) = render(&GRADIENT, &[(rect(0, 0, 4, 4), rect(2, 2, 4, 4), [1.0; 4])]) else {
        return;
    };
    for y in 0..8 {
        for x in 0..8 {
            let expected = if (2..6).contains(&x) && (2..6).contains(&y) {
                GRADIENT[(y - 2) * 4 + (x - 2)]
            } else {
                [0; 4]
            };
            assert_eq!(out[y * 8 + x], expected, "at ({x}, {y})");
        }
    }
}

#[test]
fn opacity_and_tint_scale_premultiplied_color() {
    let Some(out) = render(
        &[[200, 100, 50, 255]; 16],
        &[(rect(0, 0, 4, 4), rect(0, 0, 4, 4), [0.5; 4])],
    ) else {
        return;
    };
    for y in 0..4 {
        for x in 0..4 {
            assert_near(out[y * 8 + x], [100, 50, 25, 128], (x, y));
        }
    }
}

#[test]
fn blend_is_premultiplied_over() {
    const RED: Texel = [255, 0, 0, 255];
    const HALF_GREEN: Texel = [0, 128, 0, 128];
    // Left half opaque red, right half premultiplied half-alpha green.
    let source: [Texel; 16] = std::array::from_fn(|i| if i % 4 < 2 { RED } else { HALF_GREEN });
    let Some(out) = render(
        &source,
        &[
            (rect(0, 0, 2, 4), rect(0, 0, 2, 4), [1.0; 4]),
            (rect(2, 0, 2, 4), rect(1, 0, 2, 4), [1.0; 4]),
        ],
    ) else {
        return;
    };
    for y in 0..4 {
        assert_near(out[y * 8], RED, (0, y));
        // green + (1 - 128/255) * red
        assert_near(out[y * 8 + 1], [127, 128, 0, 255], (1, y));
        assert_near(out[y * 8 + 2], HALF_GREEN, (2, y));
        assert_eq!(out[y * 8 + 3], [0; 4]);
    }
}

/// Quirk kept from C++: sources are de-duplicated by image view, and each
/// source's clamp comes from the first sprite using it, so the second
/// sprite (columns 2-3) is clamped to the first's columns 0-1 and samples
/// column 1's texel center.
#[test]
fn two_sprites_one_source_share_first_clamp() {
    let Some(out) = render_with(
        &GRADIENT,
        &[
            (rect(0, 0, 2, 4), rect(0, 0, 2, 4), [1.0; 4]),
            (rect(2, 0, 2, 4), rect(4, 0, 2, 4), [1.0; 4]),
        ],
        true,
    ) else {
        return;
    };
    for y in 0..4 {
        assert_near(out[y * 8], GRADIENT[y * 4], (0, y));
        assert_near(out[y * 8 + 1], GRADIENT[y * 4 + 1], (1, y));
        assert_near(out[y * 8 + 4], GRADIENT[y * 4 + 1], (4, y));
        assert_near(out[y * 8 + 5], GRADIENT[y * 4 + 1], (5, y));
    }
}

/// Quirk kept from C++: `end()` with no sprites returns before recording
/// anything, even a pending clear, and leaves the batch in progress (so
/// dropping it is the C++ "Closing spritebatch without calling End()").
#[test]
fn empty_end_records_nothing() {
    let Some(dev) = test_device() else {
        return;
    };
    let frame = frame(&dev, &GRADIENT);
    let mut batch = dev.batch();
    batch.begin(frame.cb, frame.target_view, TARGET);
    batch.clear([0.0; 4]);
    batch.end();
    let out = frame.finish();
    assert!(
        out.iter().all(|&t| t == [255; 4]),
        "the target changed: {out:?}"
    );
    let dropped = catch_unwind(AssertUnwindSafe(|| drop(batch)));
    assert!(dropped.is_err(), "the batch was no longer in progress");
}

fn panic_message(payload: &(dyn std::any::Any + Send)) -> String {
    payload
        .downcast_ref::<String>()
        .cloned()
        .or_else(|| payload.downcast_ref::<&str>().map(|s| s.to_string()))
        .unwrap_or_default()
}

/// C++ `fatal()`s for more than 16 distinct sources; Rust panics.
#[test]
fn more_than_16_sources_terminates() {
    let Some(dev) = test_device() else {
        return;
    };
    let frame = frame(&dev, &GRADIENT);
    let sources: Vec<_> = (0..17).map(|_| frame.source_view()).collect();
    let result = catch_unwind(AssertUnwindSafe(|| {
        let mut batch = dev.batch();
        batch.begin(frame.cb, frame.target_view, TARGET);
        for &source in &sources {
            batch.draw(
                source,
                SOURCE_SIZE,
                &rect(0, 0, 4, 4),
                &rect(0, 0, 4, 4),
                [1.0; 4],
            );
        }
        batch.end();
    }));
    let payload = result.expect_err("17 sources did not panic");
    let message = panic_message(payload.as_ref());
    assert!(message.contains("up to 16 source"), "{message}");
}

#[test]
fn shaders_are_spirv() {
    use super::sprite_batch::{PS_SPIRV, VS_SPIRV};
    for spirv in [VS_SPIRV, PS_SPIRV] {
        assert_eq!(spirv.len() % 4, 0);
        assert_eq!(&spirv[..4], &0x0723_0203u32.to_le_bytes());
    }
}

// --- SHM client and renderer ---

/// A hardware D3D11 device on the Vulkan device's adapter, so its shared
/// resources can be imported (a WARP feeder can't be).
fn d3d11_on(dev: &TestDevice) -> (ID3D11Device, ID3D11DeviceContext) {
    let mut id = vk::PhysicalDeviceIDProperties::default();
    let mut props = vk::PhysicalDeviceProperties2::default().push_next(&mut id);
    // SAFETY: plain query on a live instance; `props` chains a live local.
    unsafe {
        dev.instance
            .get_physical_device_properties2(dev.physical_device, &mut props)
    };
    assert_ne!(id.device_luid_valid, 0, "no device LUID");
    let luid = u64::from_le_bytes(id.device_luid);
    let luid = LUID {
        LowPart: luid as u32,
        HighPart: (luid >> 32) as i32,
    };
    let (mut device, mut ctx) = (None, None);
    // SAFETY: out-pointers are valid locals.
    unsafe {
        let factory: IDXGIFactory4 = CreateDXGIFactory1().expect("DXGI factory");
        let adapter: IDXGIAdapter = factory.EnumAdapterByLuid(luid).expect("adapter");
        D3D11CreateDevice(
            &adapter,
            D3D_DRIVER_TYPE_UNKNOWN,
            HMODULE::default(),
            D3D11_CREATE_DEVICE_FLAG(0),
            None,
            D3D11_SDK_VERSION,
            Some(&mut device),
            None,
            Some(&mut ctx),
        )
    }
    .expect("D3D11 device");
    (device.unwrap(), ctx.unwrap())
}

/// Writes the feeder's 4×4 texture (BGRA, like `Texel`).
fn fill(ctx: &ID3D11DeviceContext, feeder: &Shared, texels: &[Texel; 16]) {
    // SAFETY: `texels` holds the whole 4×4 subresource at 16 bytes a row.
    unsafe {
        ctx.UpdateSubresource(
            &feeder.texture_object,
            0,
            None,
            texels.as_ptr().cast(),
            16,
            0,
        );
        ctx.Flush();
    }
}

/// Signals the feeder fence from the D3D11 queue, as the feeder does.
fn signal(ctx: &ID3D11DeviceContext, feeder: &Shared, value: u64) {
    let ctx4: ID3D11DeviceContext4 = ctx.cast().expect("ID3D11DeviceContext4");
    // SAFETY: live context and fence.
    unsafe {
        ctx4.Signal(&feeder.fence_object, value).expect("Signal");
        ctx4.Flush();
    }
}

/// A raw SHM frame for `feeder`, with the 4×4 texture size and a white tint.
fn shm_frame(feeder: &Shared) -> okb_shm::Frame {
    let mut frame = shared_frame(feeder);
    frame.config.texture_size = SOURCE_SIZE;
    frame.config.tint = [1.0; 4];
    frame
}

fn shm_client(dev: &TestDevice) -> ShmClient {
    ShmClient::new(
        dev.get_instance_proc_addr,
        &dev.instance,
        &dev.device,
        dev.physical_device,
        dev.queue,
        dev.queue_family_index,
        None,
    )
    .expect("SHM reader")
}

fn renderer(dev: &TestDevice) -> Renderer {
    Renderer::new(
        &dev.instance,
        &dev.device,
        dev.physical_device,
        dev.queue,
        dev.queue_family_index,
        0,
        None,
    )
}

impl TestDevice {
    /// Records `commands` into a fresh command buffer, submits it and waits for the queue.
    fn run(&self, commands: impl FnOnce(vk::CommandBuffer)) {
        let d = &self.device;
        // SAFETY: a fresh primary command buffer from the device's pool,
        // recorded, submitted and finished before it is freed.
        unsafe {
            let cb = d
                .allocate_command_buffers(
                    &vk::CommandBufferAllocateInfo::default()
                        .command_pool(self.pool)
                        .command_buffer_count(1),
                )
                .expect("vkAllocateCommandBuffers")[0];
            d.begin_command_buffer(cb, &vk::CommandBufferBeginInfo::default())
                .expect("vkBeginCommandBuffer");
            commands(cb);
            d.end_command_buffer(cb).expect("vkEndCommandBuffer");
            let cbs = [cb];
            d.queue_submit(
                self.queue,
                &[vk::SubmitInfo::default().command_buffers(&cbs)],
                vk::Fence::null(),
            )
            .expect("vkQueueSubmit");
            d.queue_wait_idle(self.queue).expect("vkQueueWaitIdle");
            d.free_command_buffers(self.pool, &cbs);
        }
    }

    /// An 8×8 swapchain-style image in `COLOR_ATTACHMENT_OPTIMAL`, pre-filled
    /// with opaque white so tests prove the renderer clears.
    fn swapchain_image(&self) -> vk::Image {
        let image = self.image(
            TARGET.width,
            vk::ImageUsageFlags::COLOR_ATTACHMENT
                | vk::ImageUsageFlags::TRANSFER_SRC
                | vk::ImageUsageFlags::TRANSFER_DST,
        );
        self.run(|cb| {
            self.barrier(
                cb,
                image,
                vk::ImageLayout::UNDEFINED,
                vk::ImageLayout::TRANSFER_DST_OPTIMAL,
            );
            // SAFETY: recording command buffer; live image in the stated layout.
            unsafe {
                self.device.cmd_clear_color_image(
                    cb,
                    image,
                    vk::ImageLayout::TRANSFER_DST_OPTIMAL,
                    &vk::ClearColorValue { float32: [1.0; 4] },
                    &[COLOR],
                );
            }
            self.barrier(
                cb,
                image,
                vk::ImageLayout::TRANSFER_DST_OPTIMAL,
                vk::ImageLayout::COLOR_ATTACHMENT_OPTIMAL,
            );
        });
        image
    }

    /// The texels of an 8×8 image in `COLOR_ATTACHMENT_OPTIMAL`.
    fn read(&self, image: vk::Image) -> Vec<Texel> {
        let bytes = u64::from(TARGET.width * TARGET.height * 4);
        let (readback, data) = self.host_buffer(bytes, vk::BufferUsageFlags::TRANSFER_DST);
        self.run(|cb| {
            self.barrier(
                cb,
                image,
                vk::ImageLayout::COLOR_ATTACHMENT_OPTIMAL,
                vk::ImageLayout::TRANSFER_SRC_OPTIMAL,
            );
            // SAFETY: recording command buffer; live image and buffer.
            unsafe {
                self.device.cmd_copy_image_to_buffer(
                    cb,
                    image,
                    vk::ImageLayout::TRANSFER_SRC_OPTIMAL,
                    readback,
                    &[copy_region(TARGET.width)],
                );
            }
            self.barrier(
                cb,
                image,
                vk::ImageLayout::TRANSFER_SRC_OPTIMAL,
                vk::ImageLayout::COLOR_ATTACHMENT_OPTIMAL,
            );
        });
        // SAFETY: the queue is idle and the mapping holds `bytes` bytes.
        unsafe {
            std::slice::from_raw_parts(
                data.cast::<Texel>(),
                (TARGET.width * TARGET.height) as usize,
            )
            .to_vec()
        }
    }

    /// Queue work that waits for `gate` (a timeline semaphore) to reach 1,
    /// then signals `probe`; returns `(gate, probe)`.
    fn gated_queue(&self) -> (vk::Semaphore, vk::Fence) {
        let d = &self.device;
        let mut timeline =
            vk::SemaphoreTypeCreateInfo::default().semaphore_type(vk::SemaphoreType::TIMELINE);
        // SAFETY: valid create infos on a live device; the submit's arrays
        // are live locals.
        unsafe {
            let gate = d
                .create_semaphore(
                    &vk::SemaphoreCreateInfo::default().push_next(&mut timeline),
                    None,
                )
                .expect("vkCreateSemaphore");
            let probe = d
                .create_fence(&vk::FenceCreateInfo::default(), None)
                .expect("vkCreateFence");
            let (waits, values, stages) = ([gate], [1u64], [vk::PipelineStageFlags::ALL_COMMANDS]);
            let mut timeline_info =
                vk::TimelineSemaphoreSubmitInfo::default().wait_semaphore_values(&values);
            d.queue_submit(
                self.queue,
                &[vk::SubmitInfo::default()
                    .wait_semaphores(&waits)
                    .wait_dst_stage_mask(&stages)
                    .push_next(&mut timeline_info)],
                probe,
            )
            .expect("vkQueueSubmit");
            (gate, probe)
        }
    }

    fn signaled(&self, fence: vk::Fence) -> bool {
        // SAFETY: plain query on a live fence.
        unsafe { self.device.get_fence_status(fence) }.expect("vkGetFenceStatus")
    }
}

#[test]
fn map_imports_d3d11_texture() {
    let Some(dev) = test_device() else {
        return;
    };
    let (d11, _ctx) = d3d11_on(&dev);
    let feeder = shared(&d11);
    let mut client = shm_client(&dev);
    let raw = shm_frame(&feeder);
    let mapped = client.map(&raw);
    assert_ne!(mapped.image_view, vk::ImageView::null());
    assert_eq!(mapped.size, SOURCE_SIZE);
    assert_eq!(mapped.config.tint, [1.0; 4]);
}

/// Renders the full 4×4 source at (2, 2) into `image`, waits, and returns its texels.
fn render_once(
    dev: &TestDevice,
    renderer: &mut Renderer,
    images: &[SwapchainImage],
    frame: &MappedFrame,
) -> Vec<Texel> {
    renderer.render_layers(&images[0], TARGET, frame, &[SPRITE]);
    renderer.wait_for_all(images);
    dev.read(images[0].image)
}

const SPRITE: LayerSprite = LayerSprite {
    source_rect: PixelRect {
        offset: PixelPoint { x: 0, y: 0 },
        size: SOURCE_SIZE,
        origin: Origin::TOP_LEFT,
    },
    dest_rect: PixelRect {
        offset: PixelPoint { x: 2, y: 2 },
        size: SOURCE_SIZE,
        origin: Origin::TOP_LEFT,
    },
    opacity: 1.0,
};

#[test]
fn map_reuses_resources_until_handle_changes() {
    const RED: Texel = [0, 0, 255, 255];
    const GREEN: Texel = [0, 255, 0, 255];
    let Some(dev) = test_device() else {
        return;
    };
    let (d11, ctx) = d3d11_on(&dev);
    let (a, b) = (shared(&d11), shared(&d11));
    fill(&ctx, &a, &[RED; 16]);
    fill(&ctx, &b, &[GREEN; 16]);
    let mut client = shm_client(&dev);
    let mut renderer = renderer(&dev);
    let images = renderer.images_for(&[dev.swapchain_image()]);

    let raw_a = shm_frame(&a);
    let view = client.map(&raw_a).image_view;
    // Quirk kept from C++: the size is cached with the image, so a new
    // `texture_size` for the same handle is ignored.
    let mut resized = shm_frame(&a);
    resized.config.texture_size = TARGET;
    let mapped = client.map(&resized);
    assert_eq!((mapped.image_view, mapped.size), (view, SOURCE_SIZE));
    assert_eq!(
        render_once(&dev, &mut renderer, &images, &mapped)[2 * 8 + 2],
        RED
    );

    // A new texture handle: a new image.
    let other = shm_frame(&b);
    let mapped = client.map(&other);
    assert_ne!(mapped.image_view, view);
    assert_eq!(
        render_once(&dev, &mut renderer, &images, &mapped)[2 * 8 + 2],
        GREEN
    );
}

/// C++ runs `OnSessionChanged` (and so `DropResources`) inside `MaybeGet`,
/// before the swapchain image is acquired; `drop_if_session_changed` is that
/// eager drop, so it must wait for the queue and clear the cache itself.
#[test]
fn drop_if_session_changed_waits_for_queue_and_clears_cache() {
    let Some(dev) = test_device() else {
        return;
    };
    let (d11, _ctx) = d3d11_on(&dev);
    let feeder = shared(&d11);
    let mut client = shm_client(&dev);
    let raw = shm_frame(&feeder);
    let view = client.map(&raw).image_view;

    // No session change: nothing is dropped.
    client.drop_if_session_changed();
    assert_eq!(client.map(&raw).image_view, view);
    assert!(client.is_cached(0));

    client.session_changed.set(true);
    let (gate, probe) = dev.gated_queue();
    let timeline = ash::khr::timeline_semaphore::Device::new(&dev.instance, &dev.device);
    std::thread::scope(|s| {
        let timeline = &timeline;
        s.spawn(move || {
            std::thread::sleep(Duration::from_millis(200));
            // SAFETY: a live timeline semaphore, signaled once to a higher value.
            unsafe {
                timeline
                    .signal_semaphore(&vk::SemaphoreSignalInfo::default().semaphore(gate).value(1))
            }
            .expect("vkSignalSemaphore");
        });
        client.drop_if_session_changed();
        assert!(
            dev.signaled(probe),
            "drop_if_session_changed returned before the queue drained"
        );
    });
    assert!(!client.session_changed.get());
    assert!(!client.is_cached(0), "the cache was not cleared");
    // SAFETY: the queue is idle, so neither is in use.
    unsafe {
        dev.device.destroy_fence(probe, None);
        dev.device.destroy_semaphore(gate, None);
    }
}

/// A frame whose app fence never signals still renders: `MappedFrame` carries
/// no semaphore, so the submit can't wait on it. A queued wait would stall the
/// image fence forever; the bounded wait turns that hang into a failure.
#[test]
fn submit_has_no_app_semaphore_wait() {
    let Some(dev) = test_device() else {
        return;
    };
    let (d11, ctx) = d3d11_on(&dev);
    let feeder = shared(&d11);
    fill(&ctx, &feeder, &GRADIENT);
    let mut client = shm_client(&dev);
    let mut renderer = renderer(&dev);
    let images = renderer.images_for(&[dev.swapchain_image()]);
    let mut raw = shm_frame(&feeder);
    raw.fence_in = 1; // never signaled
    assert!(!client.fence_ready(&raw));
    let mapped = client.map(&raw);

    renderer.render_layers(&images[0], TARGET, &mapped, &[SPRITE]);
    // SAFETY: live fence.
    let finished = unsafe {
        dev.device
            .wait_for_fences(&[images[0].fence], true, 5_000_000_000)
    }
    .is_ok();
    assert!(
        finished,
        "render never finished: the queue waits on the app semaphore"
    );
    let out = dev.read(images[0].image);
    for y in 0..8 {
        for x in 0..8 {
            let expected = if (2..6).contains(&x) && (2..6).contains(&y) {
                GRADIENT[(y - 2) * 4 + (x - 2)]
            } else {
                [0; 4]
            };
            assert_eq!(out[y * 8 + x], expected, "at ({x}, {y})");
        }
    }
    // SAFETY: plain query on a live fence.
    assert_eq!(unsafe { feeder.fence_object.GetCompletedValue() }, 0);
}

#[test]
fn fence_ready_rejects_negative() {
    let Some(dev) = test_device() else {
        return;
    };
    let (d11, ctx) = d3d11_on(&dev);
    let feeder = shared(&d11);
    signal(&ctx, &feeder, 5);
    let start = Instant::now();
    // SAFETY: plain query on a live fence.
    while unsafe { feeder.fence_object.GetCompletedValue() } < 5 {
        assert!(
            start.elapsed() < Duration::from_secs(5),
            "signal never landed"
        );
        std::thread::sleep(Duration::from_millis(1));
    }
    let mut client = shm_client(&dev);
    let mut raw = shm_frame(&feeder);
    for (fence_in, ready) in [(-1, false), (5, true), (6, false), (0, true)] {
        raw.fence_in = fence_in;
        assert_eq!(client.fence_ready(&raw), ready, "fence_in {fence_in}");
    }
}

#[test]
fn fence_ready_false_when_semaphore_cannot_import() {
    let Some(dev) = test_device() else {
        return;
    };
    let (d11, _ctx) = d3d11_on(&dev);
    let feeder = shared(&d11);
    let mut client = shm_client(&dev);
    let mut raw = shm_frame(&feeder);
    raw.fence = 0;
    assert!(!client.fence_ready(&raw));
    assert_eq!(client.fence_log.logged, 1);
    for _ in 0..3 {
        assert!(
            !client.fence_ready(&raw),
            "keeps retrying and returning false"
        );
    }
    assert_eq!(client.fence_log.logged, 1, "repeats are silent");
    raw.fence = u64::MAX;
    assert!(!client.fence_ready(&raw));
    assert_eq!(client.fence_log.logged, 2, "a new handle logs again");
    // ponytail: no way to force the counter query to fail on a real device,
    // so that branch shares the same `FenceLog::once` and is untested.
}

#[test]
fn can_redraw_false_after_session_change() {
    let Some(dev) = test_device() else {
        return;
    };
    let (d11, _ctx) = d3d11_on(&dev);
    let feeder = shared(&d11);
    let mut client = shm_client(&dev);
    let f = shm_frame(&feeder);
    assert!(!client.can_redraw(&f), "nothing cached yet");
    client.fence_ready(&f);
    client.map(&f);
    assert!(client.can_redraw(&f));
    let mut other = shm_frame(&feeder);
    other.texture += 4;
    assert!(!client.can_redraw(&other), "different texture handle");
    client.session_changed.set(true);
    client.drop_if_session_changed();
    assert!(!client.can_redraw(&f));
}

/// Quirk kept from C++: command buffers grow with the swapchain and never shrink.
#[test]
fn command_buffers_grow_and_are_reused() {
    let Some(dev) = test_device() else {
        return;
    };
    let mut renderer = renderer(&dev);
    let three: Vec<_> = (0..3).map(|_| dev.swapchain_image()).collect();
    let first = renderer.images_for(&three);
    let buffers: Vec<_> = first.iter().map(|i| i.command_buffer).collect();
    assert_eq!(first.iter().map(|i| i.image).collect::<Vec<_>>(), three);
    assert!(
        first.iter().all(|i| dev.signaled(i.fence)),
        "fences start signaled"
    );
    renderer.wait_for_all(&first);
    drop(first);

    let second = renderer.images_for(&three[..2]);
    assert_eq!(
        second.iter().map(|i| i.command_buffer).collect::<Vec<_>>(),
        buffers[..2]
    );
    assert_eq!(renderer.command_buffer_count(), 3);
}

// --- The session kneeboard's Vulkan graphics on unknown runtime state ---

const SESSION: xr::Session = xr::Session::NULL;
const SRGB: i64 = vk::Format::B8G8R8A8_SRGB.as_raw() as i64;

/// The layer's Vulkan graphics on the test device, with the fake runtime
/// listing `formats` and one swapchain image.
fn graphics(dev: &TestDevice, formats: &[i64]) -> (VulkanGraphics, Next) {
    let image = dev.swapchain_image().as_raw();
    CALLS.with_borrow_mut(|c| {
        c.swapchain_formats = formats.to_vec();
        c.vk_swapchain_images = vec![image];
    });
    let binding = xr::GraphicsBindingVulkanKHR {
        ty: xr::StructureType::GRAPHICS_BINDING_VULKAN_KHR,
        next: std::ptr::null(),
        instance: dev.instance.handle().as_raw() as usize as _,
        physical_device: dev.physical_device.as_raw() as usize as _,
        device: dev.device.handle().as_raw() as usize as _,
        queue_family_index: dev.queue_family_index,
        queue_index: 0,
    };
    let graphics = VulkanGraphics::new(&binding, dev.get_instance_proc_addr, std::ptr::null());
    // SAFETY: the fake next layer's entry point, for its fake instance.
    let next = unsafe {
        Next::load(
            xr::Instance::from_raw(FAKE_INSTANCE),
            fake_get_instance_proc_addr,
        )
    };
    (graphics, next)
}

fn disabled() -> bool {
    crate::DISABLED.load(Ordering::Relaxed)
}

#[test]
fn second_swapchain_forwards_and_disables() {
    let _g = setup();
    let Some(dev) = test_device() else {
        return;
    };
    let (mut graphics, next) = graphics(&dev, &[SRGB]);
    assert!(graphics.create_swapchain(&next, SESSION, TARGET).is_some());
    assert!(!disabled());
    assert!(graphics.create_swapchain(&next, SESSION, TARGET).is_none());
    assert!(disabled());
}

#[test]
fn release_inactive_swapchain_forwards_and_disables() {
    let _g = setup();
    let Some(dev) = test_device() else {
        return;
    };
    let (mut graphics, _next) = graphics(&dev, &[SRGB]);
    graphics.release_swapchain_resources();
    assert!(disabled());
}

/// The runtime does not list `VK_FORMAT_B8G8R8A8_SRGB`: C++ asks for it
/// anyway; Rust creates no swapchain.
#[test]
fn missing_srgb_format_forwards_and_disables() {
    let _g = setup();
    let Some(dev) = test_device() else {
        return;
    };
    let rgba = i64::from(vk::Format::R8G8B8A8_SRGB.as_raw());
    let (mut graphics, next) = graphics(&dev, &[rgba]);
    assert!(graphics.create_swapchain(&next, SESSION, TARGET).is_none());
    assert!(disabled());
    assert!(
        !CALLS.with_borrow(|c| c.order.contains(&"xrCreateSwapchain")),
        "created a swapchain"
    );
}

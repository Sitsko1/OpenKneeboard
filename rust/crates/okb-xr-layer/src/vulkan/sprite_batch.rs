//! C++ `Vulkan::SpriteBatch` (`src/lib/Vulkan/SpriteBatch.cpp`), with the
//! shader layout from `src/shaders/include/OpenKneeboard/Shaders/SpriteBatch.hpp`.
#![allow(unsafe_code)]

use std::io::Cursor;
use std::mem::offset_of;

use ash::vk;
use okb_shm::wire::{PixelRect, PixelSize};

use crate::compose::{bottom, bottom_f, right};
use crate::sprite_batch_layout::{BatchData, MAX_SPRITES_PER_BATCH, Vertex};

/// `src/shaders/SpriteBatch.hlsl`, compiled by dxc with
/// `-spirv -T vs_6_0 -E SpriteVertexShader -D VK=1`; `SpirvBlobs.MatchSource`
/// (C++ tests) checks the committed blob matches the source.
pub(super) const VS_SPIRV: &[u8] = include_bytes!("../../shaders/sprite_batch_vs.spv");
/// As `VS_SPIRV`, with `-spirv -T ps_6_0 -E SpritePixelShader -D VK=1`.
pub(super) const PS_SPIRV: &[u8] = include_bytes!("../../shaders/sprite_batch_ps.spv");

/// C++ `Shaders::SpriteBatch::VerticesPerSprite`; each sprite uses only 6.
const VERTICES_PER_SPRITE: usize = 8;
/// C++ `Shaders::SpriteBatch::MaxVerticesPerBatch`.
const MAX_VERTICES_PER_BATCH: usize = VERTICES_PER_SPRITE * MAX_SPRITES_PER_BATCH;

/// C++ `fatal()` on a failed `VkResult`.
pub(super) fn check<T>(result: ash::prelude::VkResult<T>, what: &str) -> T {
    result.unwrap_or_else(|e| panic!("{what} failed: {e}"))
}

struct Sprite {
    source: vk::ImageView,
    source_size: PixelSize,
    source_rect: PixelRect,
    dest_rect: PixelRect,
    color: [f32; 4],
}

/// C++ `SpriteBatch::Buffer<T>`: a persistently mapped buffer.
struct Buffer {
    buffer: vk::Buffer,
    memory: vk::DeviceMemory,
    mapping: *mut u8,
}

/// The frame between `begin` and `end`.
struct Frame {
    command_buffer: vk::CommandBuffer,
    target: vk::ImageView,
    size: PixelSize,
    clear_color: Option<[f32; 4]>,
    sprites: Vec<Sprite>,
}

pub(super) struct SpriteBatch {
    device: ash::Device,
    dynamic_rendering: ash::khr::dynamic_rendering::Device,
    allocator: Option<vk::AllocationCallbacks<'static>>,
    pipeline_layout: vk::PipelineLayout,
    pipeline: vk::Pipeline,
    pixel_shader: vk::ShaderModule,
    vertex_shader: vk::ShaderModule,
    vertex_buffer: Buffer,
    uniform_buffer: Buffer,
    sampler: vk::Sampler,
    descriptor_set_layout: vk::DescriptorSetLayout,
    descriptor_pool: vk::DescriptorPool,
    descriptor_set: vk::DescriptorSet,
    frame: Option<Frame>,
}

impl SpriteBatch {
    /// C++ `Vulkan::SpriteBatch(dispatch, physicalDevice, device, allocator, queueFamilyIndex, queueIndex)`.
    ///
    /// `device` must have the extensions and features that
    /// `xrCreateVulkanDeviceKHR` adds.
    ///
    /// # Panics
    /// On `VkResult` failure, or if no memory type is device-local,
    /// host-visible and host-coherent (C++ `fatal()`).
    pub(super) fn new(
        instance: &ash::Instance,
        device: &ash::Device,
        physical_device: vk::PhysicalDevice,
        allocator: Option<&vk::AllocationCallbacks>,
        // ponytail: C++ fetches the queue with these but never uses it.
        _queue_family_index: u32,
        _queue_index: u32,
    ) -> Self {
        // Vulkan reads the callbacks by value; a copy is as good as C++'s pointer.
        let allocator = allocator.map(|a| vk::AllocationCallbacks {
            _marker: std::marker::PhantomData,
            ..*a
        });
        let alloc = allocator.as_ref();
        let shader = |spirv: &[u8]| {
            let code = ash::util::read_spv(&mut Cursor::new(spirv)).expect("SPIR-V blob");
            // SAFETY: valid create info on a live device.
            check(
                unsafe {
                    device.create_shader_module(
                        &vk::ShaderModuleCreateInfo::default().code(&code),
                        alloc,
                    )
                },
                "vkCreateShaderModule",
            )
        };
        let pixel_shader = shader(PS_SPIRV);
        let vertex_shader = shader(VS_SPIRV);

        let memory_properties =
            // SAFETY: plain query on a live instance.
            unsafe { instance.get_physical_device_memory_properties(physical_device) };
        let buffer = |usage, size| create_buffer(device, &memory_properties, alloc, usage, size);
        let uniform_buffer = buffer(
            vk::BufferUsageFlags::UNIFORM_BUFFER,
            size_of::<BatchData>() as u64,
        );
        let vertex_buffer = buffer(
            vk::BufferUsageFlags::VERTEX_BUFFER,
            (size_of::<Vertex>() * MAX_VERTICES_PER_BATCH) as u64,
        );

        let sampler_info = vk::SamplerCreateInfo::default()
            .mag_filter(vk::Filter::LINEAR)
            .min_filter(vk::Filter::LINEAR)
            .mipmap_mode(vk::SamplerMipmapMode::NEAREST)
            .address_mode_u(vk::SamplerAddressMode::CLAMP_TO_EDGE)
            .address_mode_v(vk::SamplerAddressMode::CLAMP_TO_EDGE)
            .address_mode_w(vk::SamplerAddressMode::MIRRORED_REPEAT)
            .max_lod(vk::LOD_CLAMP_NONE);
        // SAFETY: valid create info on a live device.
        let sampler = check(
            unsafe { device.create_sampler(&sampler_info, alloc) },
            "vkCreateSampler",
        );

        let (descriptor_set_layout, descriptor_pool, descriptor_set) =
            create_descriptor_set(device, alloc, sampler);
        let (pipeline_layout, pipeline) = create_pipeline(
            device,
            alloc,
            descriptor_set_layout,
            vertex_shader,
            pixel_shader,
        );

        Self {
            device: device.clone(),
            dynamic_rendering: ash::khr::dynamic_rendering::Device::new(instance, device),
            allocator,
            pipeline_layout,
            pipeline,
            pixel_shader,
            vertex_shader,
            vertex_buffer,
            uniform_buffer,
            sampler,
            descriptor_set_layout,
            descriptor_pool,
            descriptor_set,
            frame: None,
        }
    }

    /// Starts a batch; `target` MUST be in `COLOR_ATTACHMENT_OPTIMAL`.
    ///
    /// # Panics
    /// If a batch is already in progress (C++ `fatal()`).
    pub(super) fn begin(&mut self, cb: vk::CommandBuffer, target: vk::ImageView, size: PixelSize) {
        assert!(
            self.frame.is_none(),
            "Begin() called but already in progress; did you call End()?"
        );
        self.frame = Some(Frame {
            command_buffer: cb,
            target,
            size,
            clear_color: None,
            sprites: Vec::new(),
        });
    }

    /// # Panics
    /// Outside `begin`/`end` (C++ `fatal()`).
    pub(super) fn clear(&mut self, color: [f32; 4]) {
        self.frame
            .as_mut()
            .expect("Calling Clear() without Begin()")
            .clear_color = Some(color);
    }

    /// # Panics
    /// Outside `begin`/`end` (C++ `fatal()`).
    pub(super) fn draw(
        &mut self,
        source: vk::ImageView,
        source_size: PixelSize,
        source_rect: &PixelRect,
        dest_rect: &PixelRect,
        color: [f32; 4],
    ) {
        self.frame
            .as_mut()
            .expect("Calling Draw() without Begin()")
            .sprites
            .push(Sprite {
                source,
                source_size,
                source_rect: *source_rect,
                dest_rect: *dest_rect,
                color,
            });
    }

    /// # Panics
    /// Without `begin`, or with more than 16 distinct sources (C++
    /// `fatal()`), or more vertices than the vertex buffer holds.
    pub(super) fn end(&mut self) {
        let frame = self.frame.as_ref().expect("Calling End() without Begin()");
        // Quirk kept from C++: an empty batch records nothing (not even a
        // pending clear) and stays in progress.
        if frame.sprites.is_empty() {
            return;
        }
        let frame = self.frame.take().expect("checked above");

        let mut batch_data = BatchData::new([frame.size.width as f32, frame.size.height as f32]);
        // Quirk kept from C++: sources are de-duplicated by image view, and
        // each source's clamp and dimensions come from the FIRST sprite using it.
        let mut sources: Vec<vk::ImageView> = Vec::new();
        let mut vertices = Vec::with_capacity(frame.sprites.len() * VERTICES_PER_SPRITE);
        for sprite in &frame.sprites {
            let index = match sources.iter().position(|&s| s == sprite.source) {
                Some(index) => index,
                None => {
                    // C++ writes past its arrays before its own check (UB);
                    // Rust panics with that check's message first.
                    assert!(
                        sources.len() < MAX_SPRITES_PER_BATCH,
                        "OpenKneeboard's Vulkan Spritebatch only supports up to \
                         {MAX_SPRITES_PER_BATCH} source imeages"
                    );
                    sources.push(sprite.source);
                    let i = sources.len() - 1;
                    let (width, height) = (
                        sprite.source_size.width as f32,
                        sprite.source_size.height as f32,
                    );
                    batch_data.source_dimensions[i] = [width, height];
                    let r = &sprite.source_rect;
                    batch_data.source_clamp[i] = [
                        (r.offset.x as f32 + 0.5) / width,
                        (r.offset.y as f32 + 0.5) / height,
                        (r.offset.x as f32 + r.size.width as f32 - 0.5) / width,
                        (bottom_f(r) - 0.5) / height,
                    ];
                    i
                }
            };

            let r = &sprite.source_rect;
            let src_tl = [r.offset.x as f32, r.offset.y as f32];
            let src_br = [right(r) as f32, bottom(r) as f32];
            let src_bl = [src_tl[0], src_br[1]];
            let src_tr = [src_br[0], src_tl[1]];

            let d = &sprite.dest_rect;
            let (left, top) = (d.offset.x as f32, d.offset.y as f32);
            let (right, bottom) = (right(d) as f32, bottom(d) as f32);
            let dst_tl = [left, top, 0.0, 1.0];
            let dst_br = [right, bottom, 0.0, 1.0];
            let dst_tr = [right, top, 0.0, 1.0];
            let dst_bl = [left, bottom, 0.0, 1.0];

            let vertex = |tex_coord, position| Vertex {
                position,
                color: sprite.color,
                tex_coord,
                texture_index: index as u32,
            };
            vertices.extend([
                // First triangle: excludes top right
                vertex(src_bl, dst_bl),
                vertex(src_tl, dst_tl),
                vertex(src_br, dst_br),
                // Second triangle: excludes bottom left
                vertex(src_tl, dst_tl),
                vertex(src_tr, dst_tr),
                vertex(src_br, dst_br),
            ]);
        }
        // C++ overflows the vertex buffer here (UB); Rust panics instead.
        assert!(
            vertices.len() <= MAX_VERTICES_PER_BATCH,
            "{} vertices exceed the {MAX_VERTICES_PER_BATCH}-vertex buffer",
            vertices.len()
        );

        let (cb, d) = (frame.command_buffer, &self.device);
        let extent = vk::Extent2D {
            width: frame.size.width,
            height: frame.size.height,
        };
        let full = vk::Rect2D {
            offset: vk::Offset2D { x: 0, y: 0 },
            extent,
        };
        let color_attachments = [vk::RenderingAttachmentInfo::default()
            .image_view(frame.target)
            .image_layout(vk::ImageLayout::COLOR_ATTACHMENT_OPTIMAL)
            .load_op(vk::AttachmentLoadOp::LOAD)
            .store_op(vk::AttachmentStoreOp::STORE)];
        let render_info = vk::RenderingInfo::default()
            .render_area(full)
            .layer_count(1)
            .color_attachments(&color_attachments);
        let viewport = vk::Viewport {
            x: 0.0,
            y: 0.0,
            width: frame.size.width as f32,
            height: frame.size.height as f32,
            min_depth: 0.0,
            max_depth: 1.0,
        };
        let source_infos: Vec<_> = sources
            .iter()
            .map(|&view| {
                vk::DescriptorImageInfo::default()
                    .image_view(view)
                    .image_layout(vk::ImageLayout::SHADER_READ_ONLY_OPTIMAL)
            })
            .collect();
        let uniform_info = [vk::DescriptorBufferInfo::default()
            .buffer(self.uniform_buffer.buffer)
            .range(size_of::<BatchData>() as u64)];
        let writes = [
            vk::WriteDescriptorSet::default()
                .dst_set(self.descriptor_set)
                .dst_binding(1)
                .descriptor_type(vk::DescriptorType::SAMPLED_IMAGE)
                .image_info(&source_infos),
            vk::WriteDescriptorSet::default()
                .dst_set(self.descriptor_set)
                .dst_binding(2)
                .descriptor_type(vk::DescriptorType::UNIFORM_BUFFER)
                .buffer_info(&uniform_info),
        ];

        // Quirk kept from C++: one vertex buffer, one uniform buffer and one
        // descriptor set, rewritten by every `end()`, so a batch must finish
        // on the GPU before the next `end()`.
        // SAFETY: the mappings hold the vertex buffer's
        // `MAX_VERTICES_PER_BATCH` vertices (checked above) and one
        // `BatchData`; `Vertex` and `BatchData` are all `f32`/`u32`, without
        // padding. `cb` is recording (the caller's promise, as in C++), and
        // every handle recorded is live; the info structs outlive the calls.
        unsafe {
            std::ptr::copy_nonoverlapping(
                vertices.as_ptr().cast::<u8>(),
                self.vertex_buffer.mapping,
                size_of_val(vertices.as_slice()),
            );
            std::ptr::copy_nonoverlapping(
                (&raw const batch_data).cast::<u8>(),
                self.uniform_buffer.mapping,
                size_of::<BatchData>(),
            );

            // Quirk kept from C++: no layout transitions; `target` is assumed
            // to be in `COLOR_ATTACHMENT_OPTIMAL`.
            self.dynamic_rendering.cmd_begin_rendering(cb, &render_info);
            d.cmd_set_viewport(cb, 0, &[viewport]);
            d.cmd_set_scissor(cb, 0, &[full]);
            d.cmd_bind_pipeline(cb, vk::PipelineBindPoint::GRAPHICS, self.pipeline);
            d.cmd_bind_vertex_buffers(cb, 0, &[self.vertex_buffer.buffer], &[0]);
            d.update_descriptor_sets(&writes, &[]);
            d.cmd_bind_descriptor_sets(
                cb,
                vk::PipelineBindPoint::GRAPHICS,
                self.pipeline_layout,
                0,
                &[self.descriptor_set],
                &[],
            );
            if let Some(color) = frame.clear_color {
                let clear = vk::ClearAttachment {
                    aspect_mask: vk::ImageAspectFlags::COLOR,
                    color_attachment: 0,
                    clear_value: vk::ClearValue {
                        color: vk::ClearColorValue { float32: color },
                    },
                };
                let rect = vk::ClearRect {
                    rect: full,
                    base_array_layer: 0,
                    layer_count: 1,
                };
                d.cmd_clear_attachments(cb, &[clear], &[rect]);
            }
            d.cmd_draw(cb, vertices.len() as u32, 1, 0, 0);
            self.dynamic_rendering.cmd_end_rendering(cb);
        }
    }
}

impl Drop for SpriteBatch {
    fn drop(&mut self) {
        // C++ `fatal()`s here; skip while already unwinding, which would abort.
        if self.frame.is_some() && !std::thread::panicking() {
            panic!("Closing spritebatch without calling End()");
        }
        let (d, alloc) = (&self.device, self.allocator.as_ref());
        // SAFETY: every handle came from `d` with `alloc` and is destroyed
        // once, in reverse C++ member order; the caller has finished with
        // the GPU work, as C++ requires.
        unsafe {
            d.destroy_descriptor_pool(self.descriptor_pool, alloc);
            d.destroy_descriptor_set_layout(self.descriptor_set_layout, alloc);
            d.destroy_sampler(self.sampler, alloc);
            for buffer in [&self.uniform_buffer, &self.vertex_buffer] {
                d.unmap_memory(buffer.memory);
                d.free_memory(buffer.memory, alloc);
                d.destroy_buffer(buffer.buffer, alloc);
            }
            d.destroy_shader_module(self.vertex_shader, alloc);
            d.destroy_shader_module(self.pixel_shader, alloc);
            d.destroy_pipeline(self.pipeline, alloc);
            d.destroy_pipeline_layout(self.pipeline_layout, alloc);
        }
    }
}

/// C++ `Vulkan::FindMemoryType`: the first type in `filter` whose flags
/// contain all of `flags`.
pub(super) fn find_memory_type(
    properties: &vk::PhysicalDeviceMemoryProperties,
    filter: u32,
    flags: vk::MemoryPropertyFlags,
) -> Option<u32> {
    (0..properties.memory_type_count).find(|&i| {
        filter & (1 << i) != 0
            && properties.memory_types[i as usize]
                .property_flags
                .contains(flags)
    })
}

/// C++ `SpriteBatch::CreateBuffer`.
fn create_buffer(
    device: &ash::Device,
    memory_properties: &vk::PhysicalDeviceMemoryProperties,
    alloc: Option<&vk::AllocationCallbacks>,
    usage: vk::BufferUsageFlags,
    size: u64,
) -> Buffer {
    let info = vk::BufferCreateInfo::default()
        .size(size)
        .usage(usage)
        .sharing_mode(vk::SharingMode::EXCLUSIVE);
    // SAFETY: valid create infos on a live device; the memory is bound once
    // and stays mapped until `SpriteBatch::drop`.
    unsafe {
        let buffer = check(device.create_buffer(&info, alloc), "vkCreateBuffer");
        let requirements = device.get_buffer_memory_requirements(buffer);
        let memory_type = find_memory_type(
            memory_properties,
            requirements.memory_type_bits,
            vk::MemoryPropertyFlags::DEVICE_LOCAL
                | vk::MemoryPropertyFlags::HOST_VISIBLE
                | vk::MemoryPropertyFlags::HOST_COHERENT,
        )
        .expect("Couldn't find compatible memory type for vertex buffer");
        let memory = check(
            device.allocate_memory(
                &vk::MemoryAllocateInfo::default()
                    .allocation_size(requirements.size)
                    .memory_type_index(memory_type),
                alloc,
            ),
            "vkAllocateMemory",
        );
        check(
            device.bind_buffer_memory(buffer, memory, 0),
            "vkBindBufferMemory",
        );
        let mapping = check(
            device.map_memory(memory, 0, requirements.size, vk::MemoryMapFlags::empty()),
            "vkMapMemory",
        );
        Buffer {
            buffer,
            memory,
            mapping: mapping.cast(),
        }
    }
}

/// C++ `SpriteBatch::CreateDescriptorSet`.
fn create_descriptor_set(
    device: &ash::Device,
    alloc: Option<&vk::AllocationCallbacks>,
    sampler: vk::Sampler,
) -> (
    vk::DescriptorSetLayout,
    vk::DescriptorPool,
    vk::DescriptorSet,
) {
    let samplers = [sampler];
    let bindings = [
        vk::DescriptorSetLayoutBinding::default()
            .binding(0)
            .descriptor_type(vk::DescriptorType::SAMPLER)
            .descriptor_count(1)
            .stage_flags(vk::ShaderStageFlags::FRAGMENT)
            .immutable_samplers(&samplers),
        vk::DescriptorSetLayoutBinding::default()
            .binding(1)
            .descriptor_type(vk::DescriptorType::SAMPLED_IMAGE)
            .descriptor_count(MAX_SPRITES_PER_BATCH as u32)
            .stage_flags(vk::ShaderStageFlags::FRAGMENT),
        vk::DescriptorSetLayoutBinding::default()
            .binding(2)
            .descriptor_type(vk::DescriptorType::UNIFORM_BUFFER)
            .descriptor_count(1)
            .stage_flags(vk::ShaderStageFlags::VERTEX | vk::ShaderStageFlags::FRAGMENT),
    ];
    let binding_flags = [
        vk::DescriptorBindingFlags::empty(),
        vk::DescriptorBindingFlags::PARTIALLY_BOUND,
        vk::DescriptorBindingFlags::PARTIALLY_BOUND,
    ];
    let mut flags_info =
        vk::DescriptorSetLayoutBindingFlagsCreateInfo::default().binding_flags(&binding_flags);
    let layout_info = vk::DescriptorSetLayoutCreateInfo::default()
        .bindings(&bindings)
        .push_next(&mut flags_info);
    // Quirk kept from C++: the pool has no `UNIFORM_BUFFER` size.
    let pool_sizes = [
        vk::DescriptorPoolSize {
            ty: vk::DescriptorType::SAMPLER,
            descriptor_count: 1,
        },
        vk::DescriptorPoolSize {
            ty: vk::DescriptorType::SAMPLED_IMAGE,
            descriptor_count: MAX_SPRITES_PER_BATCH as u32,
        },
    ];
    let pool_info = vk::DescriptorPoolCreateInfo::default()
        .max_sets(1)
        .pool_sizes(&pool_sizes);
    // SAFETY: valid create infos (their chains and arrays are live locals)
    // on a live device.
    unsafe {
        let layout = check(
            device.create_descriptor_set_layout(&layout_info, alloc),
            "vkCreateDescriptorSetLayout",
        );
        let pool = check(
            device.create_descriptor_pool(&pool_info, alloc),
            "vkCreateDescriptorPool",
        );
        let layouts = [layout];
        let set = check(
            device.allocate_descriptor_sets(
                &vk::DescriptorSetAllocateInfo::default()
                    .descriptor_pool(pool)
                    .set_layouts(&layouts),
            ),
            "vkAllocateDescriptorSets",
        )[0];
        (layout, pool, set)
    }
}

/// C++ `SpriteBatch::CreatePipeline`.
fn create_pipeline(
    device: &ash::Device,
    alloc: Option<&vk::AllocationCallbacks>,
    descriptor_set_layout: vk::DescriptorSetLayout,
    vertex_shader: vk::ShaderModule,
    pixel_shader: vk::ShaderModule,
) -> (vk::PipelineLayout, vk::Pipeline) {
    let set_layouts = [descriptor_set_layout];
    let layout_info = vk::PipelineLayoutCreateInfo::default().set_layouts(&set_layouts);
    // SAFETY: valid create info on a live device.
    let layout = check(
        unsafe { device.create_pipeline_layout(&layout_info, alloc) },
        "vkCreatePipelineLayout",
    );

    let vertex_bindings = [vk::VertexInputBindingDescription {
        binding: 0,
        stride: size_of::<Vertex>() as u32,
        input_rate: vk::VertexInputRate::VERTEX,
    }];
    let attribute = |location, format, offset: usize| vk::VertexInputAttributeDescription {
        location,
        binding: 0,
        format,
        offset: offset as u32,
    };
    let vertex_attributes = [
        attribute(
            0,
            vk::Format::R32G32B32A32_SFLOAT,
            offset_of!(Vertex, position),
        ),
        attribute(
            1,
            vk::Format::R32G32B32A32_SFLOAT,
            offset_of!(Vertex, color),
        ),
        attribute(2, vk::Format::R32G32_SFLOAT, offset_of!(Vertex, tex_coord)),
        attribute(3, vk::Format::R32_UINT, offset_of!(Vertex, texture_index)),
    ];
    let vertex = vk::PipelineVertexInputStateCreateInfo::default()
        .vertex_binding_descriptions(&vertex_bindings)
        .vertex_attribute_descriptions(&vertex_attributes);
    let input_assembly = vk::PipelineInputAssemblyStateCreateInfo::default()
        .topology(vk::PrimitiveTopology::TRIANGLE_LIST);
    let rasterization = vk::PipelineRasterizationStateCreateInfo::default()
        .polygon_mode(vk::PolygonMode::FILL)
        .cull_mode(vk::CullModeFlags::BACK)
        .front_face(vk::FrontFace::CLOCKWISE)
        .line_width(1.0);
    let blend_attachments = [vk::PipelineColorBlendAttachmentState {
        blend_enable: vk::TRUE,
        src_color_blend_factor: vk::BlendFactor::ONE,
        dst_color_blend_factor: vk::BlendFactor::ONE_MINUS_SRC_ALPHA,
        color_blend_op: vk::BlendOp::ADD,
        src_alpha_blend_factor: vk::BlendFactor::ONE,
        dst_alpha_blend_factor: vk::BlendFactor::ONE_MINUS_SRC_ALPHA,
        alpha_blend_op: vk::BlendOp::ADD,
        color_write_mask: vk::ColorComponentFlags::RGBA,
    }];
    let color_blend =
        vk::PipelineColorBlendStateCreateInfo::default().attachments(&blend_attachments);
    let viewport = vk::PipelineViewportStateCreateInfo::default()
        .viewport_count(1)
        .scissor_count(1);
    let multisample = vk::PipelineMultisampleStateCreateInfo::default()
        .rasterization_samples(vk::SampleCountFlags::TYPE_1)
        .min_sample_shading(1.0);
    let stages = [
        vk::PipelineShaderStageCreateInfo::default()
            .stage(vk::ShaderStageFlags::VERTEX)
            .module(vertex_shader)
            .name(c"SpriteVertexShader"),
        vk::PipelineShaderStageCreateInfo::default()
            .stage(vk::ShaderStageFlags::FRAGMENT)
            .module(pixel_shader)
            .name(c"SpritePixelShader"),
    ];
    let color_formats = [vk::Format::B8G8R8A8_UNORM];
    let mut rendering =
        vk::PipelineRenderingCreateInfo::default().color_attachment_formats(&color_formats);
    let dynamic_states = [vk::DynamicState::VIEWPORT, vk::DynamicState::SCISSOR];
    let dynamic_state =
        vk::PipelineDynamicStateCreateInfo::default().dynamic_states(&dynamic_states);
    let depth_stencil = vk::PipelineDepthStencilStateCreateInfo::default();
    let info = vk::GraphicsPipelineCreateInfo::default()
        .push_next(&mut rendering)
        .stages(&stages)
        .vertex_input_state(&vertex)
        .input_assembly_state(&input_assembly)
        .viewport_state(&viewport)
        .rasterization_state(&rasterization)
        .multisample_state(&multisample)
        .depth_stencil_state(&depth_stencil)
        .color_blend_state(&color_blend)
        .dynamic_state(&dynamic_state)
        .layout(layout)
        .base_pipeline_index(-1);
    // SAFETY: `info` and everything it points to are live locals; the
    // shader modules and layout are live.
    let pipeline =
        unsafe { device.create_graphics_pipelines(vk::PipelineCache::null(), &[info], alloc) }
            .map_err(|(_, e)| e);
    (layout, check(pipeline, "vkCreateGraphicsPipelines")[0])
}

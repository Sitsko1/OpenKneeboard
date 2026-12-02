//! The sprite batch shader layout shared by the D3D12 and Vulkan batches (C++
//! `src/shaders/include/OpenKneeboard/Shaders/SpriteBatch.hpp`).
#![forbid(unsafe_code)]

use std::mem::offset_of;

/// C++ `Shaders::SpriteBatch::MaxSpritesPerBatch`.
pub(crate) const MAX_SPRITES_PER_BATCH: usize = 16;

/// C++ `Shaders::SpriteBatch::UniformBuffer` (HLSL `BatchData`).
#[repr(C)]
pub(crate) struct BatchData {
    pub(crate) source_clamp: [[f32; 4]; MAX_SPRITES_PER_BATCH],
    pub(crate) source_dimensions: [[f32; 2]; MAX_SPRITES_PER_BATCH],
    pub(crate) target_dimensions: [f32; 2],
}
const _: () = assert!(offset_of!(BatchData, source_clamp) == 0);
const _: () = assert!(offset_of!(BatchData, source_dimensions) == 256);
const _: () = assert!(offset_of!(BatchData, target_dimensions) == 384);
const _: () = assert!(size_of::<BatchData>() == 392);

impl BatchData {
    /// Zeroed sources, as C++ value-initializes them.
    pub(crate) fn new(target_dimensions: [f32; 2]) -> Self {
        Self {
            source_clamp: [[0.0; 4]; MAX_SPRITES_PER_BATCH],
            source_dimensions: [[0.0; 2]; MAX_SPRITES_PER_BATCH],
            target_dimensions,
        }
    }
}

/// C++ `Shaders::SpriteBatch::Vertex`; `position` is `[x, y, 0, 1]`.
#[repr(C)]
#[derive(Clone, Copy)]
pub(crate) struct Vertex {
    pub(crate) position: [f32; 4],
    pub(crate) color: [f32; 4],
    pub(crate) tex_coord: [f32; 2],
    pub(crate) texture_index: u32,
}
const _: () = assert!(size_of::<Vertex>() == 44);

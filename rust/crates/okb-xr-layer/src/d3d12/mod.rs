//! The D3D12 boundary: SHM texture mapping, the sprite batch, the upload ring
//! that replaces DirectXTK12 `GraphicsMemory`, and the renderer (C++
//! `SHM::D3D12`, `D3D12::*`).

mod renderer;
mod shm_client;
mod sprite_batch;
#[cfg(test)]
pub(crate) mod tests;
mod upload;

pub use renderer::{Renderer, SwapchainImage, SwapchainResources};
pub use shm_client::{MappedFrame, ShmClient};

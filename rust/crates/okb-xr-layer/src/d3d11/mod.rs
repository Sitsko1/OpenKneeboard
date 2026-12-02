//! The D3D11 boundary: SHM texture mapping, device-context state, the sprite
//! batch and the renderer (C++ `SHM::D3D11`, `D3D11::*`).

mod graphics;
mod renderer;
mod shm_client;
mod sprite_batch;
mod state;
#[cfg(test)]
pub(crate) mod tests;

pub(crate) use graphics::D3d11Graphics;
pub use renderer::{Renderer, SwapchainImage};
pub use shm_client::{MappedFrame, ShmClient};
pub use state::DeviceContextState;

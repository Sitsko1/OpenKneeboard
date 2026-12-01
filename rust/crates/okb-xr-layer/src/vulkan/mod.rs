//! Vulkan support for `XR_KHR_vulkan_enable2`: the SHM reader, the sprite
//! batch, the renderer and the session kneeboard (C++ `SHM::Vulkan`,
//! `Vulkan::SpriteBatch`, `OpenXRVulkanKneeboard`).

pub(crate) mod create_info;
mod graphics;
mod renderer;
mod shm_client;
mod sprite_batch;
#[cfg(test)]
pub(crate) mod tests;

pub(crate) use graphics::VulkanGraphics;
pub use renderer::{Renderer, SwapchainImage};
pub use shm_client::{MappedFrame, ShmClient};

//! Vulkan support for `XR_KHR_vulkan_enable2`: the SHM reader, the sprite
//! batch and the renderer (C++ `SHM::Vulkan`, `Vulkan::SpriteBatch`,
//! `OpenXRVulkanKneeboard`).

pub(crate) mod create_info;
#[cfg_attr(
    not(test),
    expect(dead_code, reason = "Vulkan sessions (a later task) use it")
)]
mod renderer;
#[cfg_attr(
    not(test),
    expect(dead_code, reason = "Vulkan sessions (a later task) use it")
)]
mod shm_client;
#[cfg_attr(not(test), expect(dead_code, reason = "the Vulkan renderer uses it"))]
mod sprite_batch;
#[cfg(test)]
mod tests;

#[cfg_attr(
    not(test),
    expect(unused_imports, reason = "Vulkan sessions (a later task) use them")
)]
pub use renderer::{Renderer, SwapchainImage};
#[cfg_attr(
    not(test),
    expect(unused_imports, reason = "Vulkan sessions (a later task) use them")
)]
pub use shm_client::{MappedFrame, ShmClient};

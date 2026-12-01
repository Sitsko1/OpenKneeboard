//! Vulkan support for `XR_KHR_vulkan_enable2`.

pub(crate) mod create_info;
#[cfg_attr(
    not(test),
    expect(dead_code, reason = "the Vulkan renderer (a later task) uses it")
)]
mod sprite_batch;
#[cfg(test)]
mod tests;

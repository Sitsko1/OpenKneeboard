//! Swapchain helpers shared by the D3D11, D3D12 and Vulkan kneeboards.
#![allow(unsafe_code)]

use std::ptr;

use okb_shm::wire::PixelSize;
use openxr_sys as xr;
use windows::Win32::Graphics::Dxgi::Common::{
    DXGI_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
    DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
};

use crate::{Next, failed, log};

/// C++ `OpenXRD3D11Kneeboard::GetDXGIFormats`, shared with D3D12 as C++ does: `(texture, render target view)`.
pub(crate) fn dxgi_formats(next: &Next, session: xr::Session) -> (DXGI_FORMAT, DXGI_FORMAT) {
    let Some(formats) = swapchain_formats(next, session) else {
        return Default::default();
    };
    // The shared texture is `DXGI_FORMAT_B8G8R8A8_UNORM`.
    for (texture, rtv) in [
        (DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM),
        (DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UNORM),
    ] {
        if formats.contains(&i64::from(texture.0)) {
            return (texture, rtv);
        }
    }
    let first = DXGI_FORMAT(formats[0] as i32);
    (first, first)
}

/// The runtime's swapchain formats, logged; `None` (logged) if it lists
/// none or the call fails.
pub(crate) fn swapchain_formats(next: &Next, session: xr::Session) -> Option<Vec<i64>> {
    let enumerate = next
        .enumerate_swapchain_formats
        .expect("xrEnumerateSwapchainFormats");
    let mut count = 0;
    // SAFETY: valid out-pointer; a zero capacity takes no array.
    if failed(unsafe { enumerate(session, 0, &mut count, ptr::null_mut()) }) {
        log("Failed to get swapchain format count");
        return None;
    }
    let mut formats = vec![0i64; count as usize];
    // SAFETY: `formats` holds `count` elements.
    if failed(unsafe { enumerate(session, count, &mut count, formats.as_mut_ptr()) }) || count == 0
    {
        log("Failed to enumerate swapchain formats");
        return None;
    }
    for format in &formats {
        log(&format!("Runtime supports swapchain format: {format}"));
    }
    Some(formats)
}

/// `xrCreateSwapchain` plus the image count. Logs and returns `None` as C++ does;
/// on a zero count the swapchain is NOT destroyed (quirk kept from C++).
pub(crate) fn create_xr_swapchain(
    next: &Next,
    session: xr::Session,
    size: PixelSize,
    format: i64,
    usage: xr::SwapchainUsageFlags,
) -> Option<(xr::Swapchain, u32)> {
    log(&format!("Creating swapchain with format {format}"));
    let info = xr::SwapchainCreateInfo {
        ty: xr::StructureType::SWAPCHAIN_CREATE_INFO,
        next: ptr::null(),
        create_flags: xr::SwapchainCreateFlags::EMPTY,
        usage_flags: usage,
        format,
        sample_count: 1,
        width: size.width,
        height: size.height,
        face_count: 1,
        array_size: 1,
        mip_count: 1,
    };
    let mut swapchain = xr::Swapchain::NULL;
    // SAFETY: valid create info and out-pointer.
    let result = unsafe {
        next.create_swapchain.expect("xrCreateSwapchain")(session, &info, &mut swapchain)
    };
    if failed(result) {
        log(&format!("Failed to create swapchain: {result:?}"));
        return None;
    }

    let mut count = 0;
    // SAFETY: valid out-pointer; a zero capacity takes no array.
    let result = unsafe {
        next.enumerate_swapchain_images
            .expect("xrEnumerateSwapchainImages")(swapchain, 0, &mut count, ptr::null_mut())
    };
    if count == 0 || failed(result) {
        // Quirk kept from C++: the swapchain is not destroyed here.
        log(&format!("No images in swapchain: {result:?}"));
        return None;
    }
    log(&format!("{count} images in swapchain"));
    Some((swapchain, count))
}

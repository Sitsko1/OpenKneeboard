//! A fake "next" layer/runtime for the in-crate tests: records what the layer
//! forwards so the tests can check it passed calls through untouched.
#![allow(unsafe_code)]

use std::cell::{Cell, RefCell};
use std::ffi::{CStr, CString, c_char};
use std::sync::atomic::Ordering;
use std::sync::{Mutex, MutexGuard, PoisonError};

use ash::vk;
use openxr_sys as xr;
use xr::pfn;

use crate::{DISABLED, STATE};

pub(crate) const FAKE_INSTANCE: u64 = 0x1234;
pub(crate) const FAKE_RUNTIME_NAME: &str = "FakeRuntime";

#[derive(Default)]
pub(crate) struct Calls {
    /// `layerInfo->nextInfo` as seen by the next `xrCreateApiLayerInstance`.
    pub(crate) create_instance_next_info: Option<*mut xr::ApiLayerNextInfo>,
    pub(crate) create_session: u32,
    pub(crate) destroy_session: u32,
    pub(crate) destroy_instance: u32,
    pub(crate) create_space: u32,
    pub(crate) destroy_space: u32,
    /// `(frameEndInfo, layers, layerCount)` for each forwarded `xrEndFrame`.
    pub(crate) end_frame: Vec<(
        *const xr::FrameEndInfo,
        *const *const xr::CompositionLayerBaseHeader,
        u32,
    )>,
    /// Extension names the next `xrCreateVulkanInstanceKHR` received.
    pub(crate) vk_instance_extensions: Vec<CString>,
    /// Extension names the next `xrCreateVulkanDeviceKHR` received.
    pub(crate) vk_device_extensions: Vec<CString>,
    /// The sTypes of the `VkDeviceCreateInfo::pNext` chain it received.
    pub(crate) vk_device_chain: Vec<vk::StructureType>,
    /// Makes the fake `xrCreateVulkanInstanceKHR` fail.
    pub(crate) vk_instance_fail: bool,
    /// Makes the fake `xrCreateVulkanDeviceKHR` fail.
    pub(crate) vk_device_fail: bool,
    /// The order of the swapchain calls the fake saw, interleaved with what
    /// test `Graphics` implementations record through [`record`].
    pub(crate) order: Vec<&'static str>,
    /// `(function, its first pointer or handle argument)` for each call to the
    /// fake's `xrCreateSession`, `xrDestroySession`, `xrDestroyInstance`,
    /// `xrCreateVulkan{Instance,Device}KHR` and `xrGetInstanceProcAddr`.
    pub(crate) forwarded: Vec<(&'static str, usize)>,
    /// What the fake `xrEnumerateSwapchainFormats` lists.
    pub(crate) swapchain_formats: Vec<i64>,
    /// The `VkImage`s the fake `xrEnumerateSwapchainImages` returns.
    pub(crate) vk_swapchain_images: Vec<u64>,
    /// Makes the fake `xrAcquireSwapchainImage` fail.
    pub(crate) acquire_fail: bool,
}

fn forwarded(function: &'static str, arg: usize) {
    CALLS.with_borrow_mut(|c| c.forwarded.push((function, arg)));
}

/// Appends `what` to [`Calls::order`].
pub(crate) fn record(what: &'static str) {
    CALLS.with_borrow_mut(|c| c.order.push(what));
}

thread_local! {
    pub(crate) static CALLS: RefCell<Calls> = RefCell::default();
}

thread_local! {
    /// The clock tests give [`Kneeboard::now_ns`](crate::kneeboard::Kneeboard).
    /// 0 puts every real heartbeat stamp in the future, so never stale.
    pub(crate) static TEST_NOW_NS: Cell<i64> = const { Cell::new(0) };
    /// Every message [`crate::log`] was given.
    pub(crate) static LOGGED: RefCell<Vec<String>> = const { RefCell::new(Vec::new()) };
    /// How long the fake runtime's `xrEndFrame` takes on [`TEST_NOW_NS`].
    pub(crate) static RUNTIME_END_FRAME_NS: Cell<i64> = const { Cell::new(0) };
}

pub(crate) fn test_now() -> i64 {
    TEST_NOW_NS.get()
}

/// How many logged lines contain `needle`.
pub(crate) fn logged_containing(needle: &str) -> usize {
    LOGGED.with_borrow(|l| l.iter().filter(|m| m.contains(needle)).count())
}

static TEST_LOCK: Mutex<()> = Mutex::new(());

/// Serializes tests that touch the global layer state (needed under
/// `cargo test`; nextest already isolates tests in processes) and resets it.
pub(crate) fn setup() -> MutexGuard<'static, ()> {
    let guard = TEST_LOCK.lock().unwrap_or_else(PoisonError::into_inner);
    // A test may have poisoned them on purpose.
    STATE.clear_poison();
    *STATE.lock().unwrap() = None;
    DISABLED.store(false, Ordering::Relaxed);
    CALLS.with_borrow_mut(|c| *c = Calls::default());
    TEST_NOW_NS.set(0);
    RUNTIME_END_FRAME_NS.set(0);
    LOGGED.with_borrow_mut(Vec::clear);
    guard
}

/// Copies a Vulkan create info's extension names.
///
/// # Safety
/// `count` valid NUL-terminated names at `names`.
unsafe fn vk_names(count: u32, names: *const *const c_char) -> Vec<CString> {
    (0..count as usize)
        // SAFETY: the caller guarantees `count` valid names.
        .map(|i| unsafe { CStr::from_ptr(*names.add(i)) }.to_owned())
        .collect()
}

unsafe extern "system" fn fake_create_vulkan_instance(
    _: xr::Instance,
    info: *const xr::VulkanInstanceCreateInfoKHR,
    _: *mut xr::platform::VkInstance,
    _: *mut xr::platform::VkResult,
) -> xr::Result {
    forwarded("xrCreateVulkanInstanceKHR", info as usize);
    // SAFETY: the layer passes a valid create info wrapping a valid
    // `VkInstanceCreateInfo`.
    let names = unsafe {
        let vk_info = &*(*info).vulkan_create_info.cast::<vk::InstanceCreateInfo>();
        vk_names(
            vk_info.enabled_extension_count,
            vk_info.pp_enabled_extension_names,
        )
    };
    CALLS.with_borrow_mut(|c| {
        c.vk_instance_extensions = names;
        if c.vk_instance_fail {
            xr::Result::ERROR_RUNTIME_FAILURE
        } else {
            xr::Result::SUCCESS
        }
    })
}

unsafe extern "system" fn fake_create_vulkan_device(
    _: xr::Instance,
    info: *const xr::VulkanDeviceCreateInfoKHR,
    _: *mut xr::platform::VkDevice,
    _: *mut xr::platform::VkResult,
) -> xr::Result {
    forwarded("xrCreateVulkanDeviceKHR", info as usize);
    // SAFETY: the layer passes a valid create info wrapping a valid
    // `VkDeviceCreateInfo` whose `pNext` chain is made of valid structs.
    let (names, chain) = unsafe {
        let vk_info = &*(*info).vulkan_create_info.cast::<vk::DeviceCreateInfo>();
        let mut chain = Vec::new();
        let mut p = vk_info.p_next.cast::<vk::BaseInStructure>();
        while !p.is_null() {
            chain.push((*p).s_type);
            p = (*p).p_next;
        }
        (
            vk_names(
                vk_info.enabled_extension_count,
                vk_info.pp_enabled_extension_names,
            ),
            chain,
        )
    };
    CALLS.with_borrow_mut(|c| {
        c.vk_device_extensions = names;
        c.vk_device_chain = chain;
        if c.vk_device_fail {
            xr::Result::ERROR_RUNTIME_FAILURE
        } else {
            xr::Result::SUCCESS
        }
    })
}

unsafe extern "system" fn fake_create_session(
    _: xr::Instance,
    info: *const xr::SessionCreateInfo,
    session: *mut xr::Session,
) -> xr::Result {
    forwarded("xrCreateSession", info as usize);
    let n = CALLS.with_borrow_mut(|c| {
        c.create_session += 1;
        c.create_session
    });
    // SAFETY: the layer passes the caller's valid out-pointer through.
    unsafe { *session = xr::Session::from_raw(u64::from(n)) };
    xr::Result::SUCCESS
}

unsafe extern "system" fn fake_destroy_session(session: xr::Session) -> xr::Result {
    forwarded("xrDestroySession", session.into_raw() as usize);
    CALLS.with_borrow_mut(|c| c.destroy_session += 1);
    xr::Result::SUCCESS
}

unsafe extern "system" fn fake_destroy_instance(instance: xr::Instance) -> xr::Result {
    forwarded("xrDestroyInstance", instance.into_raw() as usize);
    CALLS.with_borrow_mut(|c| c.destroy_instance += 1);
    xr::Result::SUCCESS
}

unsafe extern "system" fn fake_end_frame(
    _: xr::Session,
    info: *const xr::FrameEndInfo,
) -> xr::Result {
    forwarded("xrEndFrame", info as usize);
    // SAFETY: the test passes a valid `FrameEndInfo`.
    let i = unsafe { &*info };
    CALLS.with_borrow_mut(|c| c.end_frame.push((info, i.layers, i.layer_count)));
    TEST_NOW_NS.set(TEST_NOW_NS.get() + RUNTIME_END_FRAME_NS.get());
    xr::Result::SUCCESS
}

unsafe extern "system" fn fake_get_system_properties(
    _: xr::Instance,
    _: xr::SystemId,
    props: *mut xr::SystemProperties,
) -> xr::Result {
    // SAFETY: the layer passes a valid `SystemProperties`.
    unsafe { (*props).graphics_properties.max_layer_count = 16 };
    xr::Result::SUCCESS
}

unsafe extern "system" fn fake_create_reference_space(
    _: xr::Session,
    _: *const xr::ReferenceSpaceCreateInfo,
    space: *mut xr::Space,
) -> xr::Result {
    let n = CALLS.with_borrow_mut(|c| {
        c.create_space += 1;
        c.create_space
    });
    // SAFETY: the layer passes a valid out-pointer.
    unsafe { *space = xr::Space::from_raw(u64::from(n)) };
    xr::Result::SUCCESS
}

unsafe extern "system" fn fake_destroy_space(_: xr::Space) -> xr::Result {
    CALLS.with_borrow_mut(|c| c.destroy_space += 1);
    xr::Result::SUCCESS
}

unsafe extern "system" fn fake_acquire_swapchain_image(
    _: xr::Swapchain,
    _: *const xr::SwapchainImageAcquireInfo,
    index: *mut u32,
) -> xr::Result {
    record("xrAcquireSwapchainImage");
    if CALLS.with_borrow(|c| c.acquire_fail) {
        return xr::Result::ERROR_RUNTIME_FAILURE;
    }
    // SAFETY: the layer passes a valid out-pointer.
    unsafe { *index = 0 };
    xr::Result::SUCCESS
}

unsafe extern "system" fn fake_enumerate_swapchain_formats(
    _: xr::Session,
    capacity: u32,
    count: *mut u32,
    formats: *mut i64,
) -> xr::Result {
    let available = CALLS.with_borrow(|c| c.swapchain_formats.clone());
    // SAFETY: the layer passes a valid count, and `capacity` formats when non-zero.
    unsafe {
        *count = available.len() as u32;
        if capacity as usize >= available.len() {
            std::ptr::copy_nonoverlapping(available.as_ptr(), formats, available.len());
        }
    }
    xr::Result::SUCCESS
}

unsafe extern "system" fn fake_create_swapchain(
    _: xr::Session,
    _: *const xr::SwapchainCreateInfo,
    swapchain: *mut xr::Swapchain,
) -> xr::Result {
    record("xrCreateSwapchain");
    // SAFETY: the layer passes a valid out-pointer.
    unsafe { *swapchain = xr::Swapchain::from_raw(0x5c) };
    xr::Result::SUCCESS
}

/// Lists [`Calls::vk_swapchain_images`] as `XrSwapchainImageVulkanKHR`s.
unsafe extern "system" fn fake_enumerate_swapchain_images(
    _: xr::Swapchain,
    capacity: u32,
    count: *mut u32,
    images: *mut xr::SwapchainImageBaseHeader,
) -> xr::Result {
    let available = CALLS.with_borrow(|c| c.vk_swapchain_images.clone());
    // SAFETY: the layer passes a valid count, and `capacity` Vulkan image
    // structs when non-zero.
    unsafe {
        *count = available.len() as u32;
        let images = images.cast::<xr::SwapchainImageVulkanKHR>();
        for (i, &image) in available.iter().enumerate().take(capacity as usize) {
            (*images.add(i)).image = image;
        }
    }
    xr::Result::SUCCESS
}

unsafe extern "system" fn fake_wait_swapchain_image(
    _: xr::Swapchain,
    _: *const xr::SwapchainImageWaitInfo,
) -> xr::Result {
    xr::Result::SUCCESS
}

unsafe extern "system" fn fake_release_swapchain_image(
    _: xr::Swapchain,
    _: *const xr::SwapchainImageReleaseInfo,
) -> xr::Result {
    xr::Result::SUCCESS
}

unsafe extern "system" fn fake_destroy_swapchain(_: xr::Swapchain) -> xr::Result {
    record("xrDestroySwapchain");
    xr::Result::SUCCESS
}

/// Leaves the location's flags clear, so the layer uses its default pose.
unsafe extern "system" fn fake_locate_space(
    _: xr::Space,
    _: xr::Space,
    _: xr::Time,
    _: *mut xr::SpaceLocation,
) -> xr::Result {
    xr::Result::SUCCESS
}

unsafe extern "system" fn fake_get_instance_properties(
    _: xr::Instance,
    props: *mut xr::InstanceProperties,
) -> xr::Result {
    // SAFETY: the layer passes a valid `InstanceProperties`.
    let props = unsafe { &mut *props };
    for (dst, src) in props.runtime_name.iter_mut().zip(FAKE_RUNTIME_NAME.bytes()) {
        *dst = src as c_char;
    }
    xr::Result::SUCCESS
}

pub(crate) unsafe extern "system" fn fake_get_instance_proc_addr(
    _: xr::Instance,
    name: *const c_char,
    function: *mut Option<pfn::VoidFunction>,
) -> xr::Result {
    forwarded("xrGetInstanceProcAddr", name as usize);
    // SAFETY: callers pass a NUL-terminated name.
    let name = unsafe { CStr::from_ptr(name) }.to_str().unwrap();
    let f = match name {
        "xrCreateSession" => void_fn!(fake_create_session, pfn::CreateSession),
        "xrDestroySession" => void_fn!(fake_destroy_session, pfn::DestroySession),
        "xrDestroyInstance" => void_fn!(fake_destroy_instance, pfn::DestroyInstance),
        "xrEndFrame" => void_fn!(fake_end_frame, pfn::EndFrame),
        "xrGetInstanceProperties" => {
            void_fn!(fake_get_instance_properties, pfn::GetInstanceProperties)
        }
        "xrGetSystemProperties" => void_fn!(fake_get_system_properties, pfn::GetSystemProperties),
        "xrCreateReferenceSpace" => {
            void_fn!(fake_create_reference_space, pfn::CreateReferenceSpace)
        }
        "xrDestroySpace" => void_fn!(fake_destroy_space, pfn::DestroySpace),
        "xrAcquireSwapchainImage" => {
            void_fn!(fake_acquire_swapchain_image, pfn::AcquireSwapchainImage)
        }
        "xrWaitSwapchainImage" => void_fn!(fake_wait_swapchain_image, pfn::WaitSwapchainImage),
        "xrReleaseSwapchainImage" => {
            void_fn!(fake_release_swapchain_image, pfn::ReleaseSwapchainImage)
        }
        "xrDestroySwapchain" => void_fn!(fake_destroy_swapchain, pfn::DestroySwapchain),
        "xrCreateSwapchain" => void_fn!(fake_create_swapchain, pfn::CreateSwapchain),
        "xrEnumerateSwapchainFormats" => {
            void_fn!(
                fake_enumerate_swapchain_formats,
                pfn::EnumerateSwapchainFormats
            )
        }
        "xrEnumerateSwapchainImages" => {
            void_fn!(
                fake_enumerate_swapchain_images,
                pfn::EnumerateSwapchainImages
            )
        }
        "xrLocateSpace" => void_fn!(fake_locate_space, pfn::LocateSpace),
        "xrCreateVulkanInstanceKHR" => {
            void_fn!(fake_create_vulkan_instance, pfn::CreateVulkanInstanceKHR)
        }
        "xrCreateVulkanDeviceKHR" => {
            void_fn!(fake_create_vulkan_device, pfn::CreateVulkanDeviceKHR)
        }
        _ => None,
    };
    // SAFETY: callers pass a valid out-pointer.
    unsafe { *function = f };
    if f.is_some() {
        xr::Result::SUCCESS
    } else {
        xr::Result::ERROR_FUNCTION_UNSUPPORTED
    }
}

pub(crate) unsafe extern "system" fn fake_create_api_layer_instance(
    _: *const xr::InstanceCreateInfo,
    layer_info: *const xr::ApiLayerCreateInfo,
    instance: *mut xr::Instance,
) -> xr::Result {
    // SAFETY: the layer passes a valid `ApiLayerCreateInfo` and out-pointer.
    unsafe {
        let next_info = (*layer_info).next_info;
        CALLS.with_borrow_mut(|c| c.create_instance_next_info = Some(next_info));
        *instance = xr::Instance::from_raw(FAKE_INSTANCE);
    }
    xr::Result::SUCCESS
}

/// A two-entry `XrApiLayerNextInfo` chain: `[0]` is ours (pointing at the
/// fake), `[1]` stands in for the layer after the fake.
pub(crate) fn next_info_chain() -> Box<[xr::ApiLayerNextInfo; 2]> {
    let entry = xr::ApiLayerNextInfo {
        struct_type: xr::LoaderInterfaceStructs::from_raw(5),
        struct_version: 1,
        struct_size: size_of::<xr::ApiLayerNextInfo>(),
        layer_name: [0; xr::MAX_API_LAYER_NAME_SIZE],
        next_get_instance_proc_addr: Some(fake_get_instance_proc_addr),
        next_create_api_layer_instance: Some(fake_create_api_layer_instance),
        next: std::ptr::null_mut(),
    };
    let mut chain = Box::new([entry, entry]);
    chain[0].next = &mut chain[1];
    chain
}

/// Runs the layer's `xrCreateApiLayerInstance` against the fake next.
pub(crate) fn create_instance() -> (xr::Result, xr::Instance, Box<[xr::ApiLayerNextInfo; 2]>) {
    create_instance_with(&[])
}

/// [`create_instance`] with the application enabling `extensions`.
pub(crate) fn create_instance_with(
    extensions: &[&CStr],
) -> (xr::Result, xr::Instance, Box<[xr::ApiLayerNextInfo; 2]>) {
    let names: Vec<*const c_char> = extensions.iter().map(|e| e.as_ptr()).collect();
    let mut chain = next_info_chain();
    // SAFETY: all-zero is a valid `InstanceCreateInfo`/`ApiLayerCreateInfo`
    // (null pointers, zero counts, empty strings).
    let (mut info, mut layer_info): (xr::InstanceCreateInfo, xr::ApiLayerCreateInfo) =
        unsafe { (std::mem::zeroed(), std::mem::zeroed()) };
    info.ty = xr::StructureType::INSTANCE_CREATE_INFO;
    info.enabled_extension_count = names.len() as u32;
    info.enabled_extension_names = names.as_ptr();
    layer_info.struct_type = xr::LoaderInterfaceStructs::from_raw(4);
    layer_info.next_info = &mut chain[0];
    let mut instance = xr::Instance::NULL;
    // SAFETY: valid pointers to live locals.
    let ret = unsafe { crate::xr_create_api_layer_instance(&info, &layer_info, &mut instance) };
    (ret, instance, chain)
}

pub(crate) fn has_kneeboard() -> bool {
    STATE.lock().unwrap().as_ref().unwrap().kneeboard.is_some()
}

#![allow(unsafe_code)]
use std::ffi::{CStr, c_char, c_void};
use std::ptr;

use openxr_sys as xr;
use xr::pfn;

use crate::identity::{LAYER_DESCRIPTION, LAYER_IMPL_VERSION, LAYER_NAME};
use crate::test_support::*;
use crate::*;

fn layer_name_c() -> std::ffi::CString {
    std::ffi::CString::new(LAYER_NAME).unwrap()
}

fn empty_request() -> xr::NegotiateApiLayerRequest {
    xr::NegotiateApiLayerRequest {
        struct_type: xr::LoaderInterfaceStructs::from_raw(2),
        struct_version: 1,
        struct_size: size_of::<xr::NegotiateApiLayerRequest>(),
        layer_interface_version: 0,
        layer_api_version: xr::Version::new(0, 0, 0),
        get_instance_proc_addr: None,
        create_api_layer_instance: None,
    }
}

fn c_str(chars: &[c_char]) -> &str {
    // SAFETY: the layer wrote a NUL-terminated string into a zeroed buffer.
    unsafe { CStr::from_ptr(chars.as_ptr()) }.to_str().unwrap()
}

fn create_session(binding: *const c_void) -> (xr::Result, xr::Session) {
    let info = xr::SessionCreateInfo {
        ty: xr::StructureType::SESSION_CREATE_INFO,
        next: binding,
        create_flags: xr::SessionCreateFlags::EMPTY,
        system_id: xr::SystemId::from_raw(1),
    };
    let mut session = xr::Session::NULL;
    // SAFETY: valid pointers to live locals.
    let ret =
        unsafe { xr_create_session(xr::Instance::from_raw(FAKE_INSTANCE), &info, &mut session) };
    (ret, session)
}

#[test]
fn negotiate_rejects_other_layer_name() {
    let _g = setup();
    let mut req = empty_request();
    // SAFETY: valid pointers to live locals.
    let ret = unsafe {
        OpenKneeboard_xrNegotiateLoaderApiLayerInterface(
            ptr::null(),
            c"XR_APILAYER_other".as_ptr(),
            &mut req,
        )
    };
    assert_eq!(ret, xr::Result::ERROR_INITIALIZATION_FAILED);
    assert!(req.get_instance_proc_addr.is_none());
}

#[test]
fn negotiate_fills_request() {
    let _g = setup();
    let mut req = empty_request();
    let name = layer_name_c();
    // SAFETY: valid pointers to live locals.
    let ret = unsafe {
        OpenKneeboard_xrNegotiateLoaderApiLayerInterface(ptr::null(), name.as_ptr(), &mut req)
    };
    assert_eq!(ret, xr::Result::SUCCESS);
    assert_eq!(req.layer_interface_version, 1);
    // C++ builds against OpenXR SDK 1.0.25: XR_CURRENT_API_VERSION.
    assert_eq!(req.layer_api_version, xr::Version::new(1, 0, 25));
    assert!(req.get_instance_proc_addr.is_some());
    assert!(req.create_api_layer_instance.is_some());
}

#[test]
fn enumerate_api_layer_properties_reports_one_layer() {
    let _g = setup();
    let mut count = 0;
    // SAFETY: capacity 0, so `properties` is not read.
    let ret = unsafe { xr_enumerate_api_layer_properties(0, &mut count, ptr::null_mut()) };
    assert_eq!((ret, count), (xr::Result::SUCCESS, 1));

    // SAFETY: all-zero is a valid `ApiLayerProperties`.
    let mut props: xr::ApiLayerProperties = unsafe { std::mem::zeroed() };
    // SAFETY: valid pointers to live locals.
    let ret = unsafe { xr_enumerate_api_layer_properties(1, &mut count, &mut props) };
    assert_eq!(ret, xr::Result::ERROR_VALIDATION_FAILURE);

    props.ty = xr::StructureType::API_LAYER_PROPERTIES;
    // SAFETY: valid pointers to live locals.
    let ret = unsafe { xr_enumerate_api_layer_properties(1, &mut count, &mut props) };
    assert_eq!(ret, xr::Result::SUCCESS);
    assert_eq!(c_str(&props.layer_name), LAYER_NAME);
    assert_eq!(c_str(&props.description), LAYER_DESCRIPTION);
    assert_eq!(props.spec_version, xr::Version::new(1, 0, 25));
    assert_eq!(props.layer_version, LAYER_IMPL_VERSION);
}

#[test]
fn enumerate_extensions_for_own_layer_is_empty() {
    let _g = setup();
    let name = layer_name_c();
    let mut count = 42;
    // SAFETY: valid pointers; `properties` is not read for our own layer.
    let ret = unsafe {
        xr_enumerate_instance_extension_properties(name.as_ptr(), 0, &mut count, ptr::null_mut())
    };
    assert_eq!((ret, count), (xr::Result::SUCCESS, 0));
}

#[test]
fn create_instance_chains_to_next() {
    let _g = setup();
    let (ret, instance, chain) = create_instance();
    assert_eq!(ret, xr::Result::SUCCESS);
    assert_eq!(instance.into_raw(), FAKE_INSTANCE);
    let seen = CALLS.with_borrow(|c| c.create_instance_next_info);
    assert_eq!(seen, Some(ptr::from_ref(&chain[1]).cast_mut()));
    assert!(STATE.lock().unwrap().is_some());
}

fn end_frame_with_layers(session: xr::Session, layers: &[*const xr::CompositionLayerBaseHeader]) {
    let info = xr::FrameEndInfo {
        ty: xr::StructureType::FRAME_END_INFO,
        next: ptr::null(),
        display_time: xr::Time::from_nanos(1),
        environment_blend_mode: xr::EnvironmentBlendMode::OPAQUE,
        layer_count: layers.len() as u32,
        layers: layers.as_ptr(),
    };
    // SAFETY: valid pointer to a live local.
    let ret = unsafe { xr_end_frame(session, &info) };
    assert_eq!(ret, xr::Result::SUCCESS);
    let forwarded = CALLS.with_borrow(|c| c.end_frame.clone());
    assert_eq!(
        forwarded,
        vec![(ptr::from_ref(&info), layers.as_ptr(), layers.len() as u32)]
    );
}

fn null_vulkan_binding() -> xr::GraphicsBindingVulkanKHR {
    // SAFETY: all-zero is a valid (null handles) Vulkan binding.
    let mut binding: xr::GraphicsBindingVulkanKHR = unsafe { std::mem::zeroed() };
    binding.ty = xr::StructureType::GRAPHICS_BINDING_VULKAN_KHR;
    binding
}

#[test]
fn vulkan_session_without_enable2_passes_through() {
    let _g = setup();
    let _chain = create_instance().2;
    assert_eq!(vulkan_state(), VulkanXrState::NoVkEnable2);
    let binding = null_vulkan_binding();
    let (ret, session) = create_session(ptr::from_ref(&binding).cast());
    assert_eq!(ret, xr::Result::SUCCESS);
    assert!(!has_kneeboard());
    assert_eq!(
        STATE.lock().unwrap().as_ref().unwrap().runtime_name,
        FAKE_RUNTIME_NAME
    );
    end_frame_with_layers(session, &[ptr::null(); 2]);
}

fn d3d12_binding() -> (
    xr::GraphicsBindingD3D12KHR,
    (
        windows::Win32::Graphics::Direct3D12::ID3D12Device,
        windows::Win32::Graphics::Direct3D12::ID3D12CommandQueue,
    ),
) {
    use windows::core::Interface;
    let (device, queue) = crate::d3d12::tests::warp12();
    let binding = xr::GraphicsBindingD3D12KHR {
        ty: xr::StructureType::GRAPHICS_BINDING_D3D12_KHR,
        next: ptr::null(),
        device: device.as_raw(),
        queue: queue.as_raw(),
    };
    (binding, (device, queue))
}

#[test]
fn d3d12_session_creates_kneeboard() {
    let _g = setup();
    let _chain = create_instance().2;
    let (binding, _keep) = d3d12_binding();
    let (ret, _session) = create_session(ptr::from_ref(&binding).cast());
    assert_eq!(ret, xr::Result::SUCCESS);
    assert!(has_kneeboard());
}

#[test]
fn d3d11_binding_with_null_device_falls_through_to_d3d12() {
    let _g = setup();
    let _chain = create_instance().2;
    let (d3d12, _keep) = d3d12_binding();
    let d3d11 = xr::GraphicsBindingD3D11KHR {
        ty: xr::StructureType::GRAPHICS_BINDING_D3D11_KHR,
        next: ptr::from_ref(&d3d12).cast(),
        device: ptr::null_mut(),
    };
    let (ret, _session) = create_session(ptr::from_ref(&d3d11).cast());
    assert_eq!(ret, xr::Result::SUCCESS);
    assert!(has_kneeboard());
}

#[test]
fn d3d12_session_end_frame_without_feeder_forwards_untouched() {
    let _g = setup();
    let _chain = create_instance().2;
    let (binding, _keep) = d3d12_binding();
    let (ret, session) = create_session(ptr::from_ref(&binding).cast());
    assert_eq!(ret, xr::Result::SUCCESS);
    assert!(has_kneeboard());
    // One game layer; the fake only compares pointers, never dereferences it.
    let game_layer: *const xr::CompositionLayerBaseHeader = ptr::without_provenance(0x10);
    end_frame_with_layers(session, &[game_layer]);
}

fn resolve(name: &CStr) -> (xr::Result, Option<usize>) {
    let mut f: Option<pfn::VoidFunction> = None;
    // SAFETY: valid pointers to live locals.
    let ret = unsafe {
        xr_get_instance_proc_addr(xr::Instance::from_raw(FAKE_INSTANCE), name.as_ptr(), &mut f)
    };
    (ret, f.map(|f| f as usize))
}

#[test]
fn vulkan_hooks_unsupported_without_enable2() {
    let _g = setup();
    let _chain = create_instance().2;
    for name in [c"xrCreateVulkanInstanceKHR", c"xrCreateVulkanDeviceKHR"] {
        // Not forwarded: the fake next would resolve both.
        assert_eq!(
            resolve(name),
            (xr::Result::ERROR_FUNCTION_UNSUPPORTED, None)
        );
    }
}

#[test]
fn vulkan_hooks_resolve_with_enable2() {
    let _g = setup();
    let _chain = create_instance_with(&[c"XR_KHR_vulkan_enable2"]).2;
    assert_eq!(
        resolve(c"xrCreateVulkanInstanceKHR"),
        (
            xr::Result::SUCCESS,
            Some(xr_create_vulkan_instance_khr as pfn::CreateVulkanInstanceKHR as usize)
        )
    );
    assert_eq!(
        resolve(c"xrCreateVulkanDeviceKHR"),
        (
            xr::Result::SUCCESS,
            Some(xr_create_vulkan_device_khr as pfn::CreateVulkanDeviceKHR as usize)
        )
    );
    // A later instance without the extension clears the flag.
    let _chain = create_instance().2;
    assert_eq!(
        resolve(c"xrCreateVulkanDeviceKHR"),
        (xr::Result::ERROR_FUNCTION_UNSUPPORTED, None)
    );
}

unsafe extern "system" fn fake_vk_get_instance_proc_addr(
    _: xr::platform::VkInstance,
    _: *const c_char,
) -> Option<unsafe extern "system" fn()> {
    None
}

const FAKE_ALLOCATOR: *const c_void = ptr::without_provenance(0x20);

thread_local! {
    /// The `pfnGetInstanceProcAddr` the hook helpers below pass.
    static HOOK_GIPA: std::cell::Cell<xr::platform::VkGetInstanceProcAddr> =
        std::cell::Cell::new(fake_vk_get_instance_proc_addr);
}

fn with_vulkan<R>(f: impl FnOnce(&mut VulkanGlobals) -> R) -> R {
    f(&mut STATE.lock().unwrap().as_mut().unwrap().vulkan)
}

fn vulkan_state() -> VulkanXrState {
    with_vulkan(|v| v.state)
}

/// Calls the instance hook's body (not the `guard`ed export) with `extensions`.
fn create_vulkan_instance_with(extensions: &[&CStr], allocator: *const c_void) -> xr::Result {
    with_vulkan_instance_info(extensions, allocator, |info| {
        let (mut vk_instance, mut vk_result) = (ptr::null(), 0);
        // SAFETY: valid pointers to live locals.
        unsafe {
            create_vulkan_instance(
                xr::Instance::from_raw(FAKE_INSTANCE),
                info,
                &mut vk_instance,
                &mut vk_result,
                &std::cell::Cell::new(None),
            )
        }
    })
}

/// Runs `call` with a valid `XrVulkanInstanceCreateInfoKHR` enabling `extensions`.
fn with_vulkan_instance_info<R>(
    extensions: &[&CStr],
    allocator: *const c_void,
    call: impl FnOnce(*const xr::VulkanInstanceCreateInfoKHR) -> R,
) -> R {
    let names: Vec<*const c_char> = extensions.iter().map(|e| e.as_ptr()).collect();
    let vk_info = ash::vk::InstanceCreateInfo::default().enabled_extension_names(&names);
    let info = xr::VulkanInstanceCreateInfoKHR {
        ty: xr::StructureType::VULKAN_INSTANCE_CREATE_INFO_KHR,
        next: ptr::null(),
        system_id: xr::SystemId::from_raw(1),
        create_flags: xr::VulkanInstanceCreateFlagsKHR::EMPTY,
        pfn_get_instance_proc_addr: Some(HOOK_GIPA.get()),
        vulkan_create_info: ptr::from_ref(&vk_info).cast(),
        vulkan_allocator: allocator,
    };
    call(&info)
}

/// Calls the device hook's body with `extensions` and `p_next`.
fn create_vulkan_device_with(extensions: &[&CStr], p_next: *const c_void) -> xr::Result {
    with_vulkan_device_info(extensions, p_next, |info| {
        let (mut vk_device, mut vk_result) = (ptr::null(), 0);
        // SAFETY: valid pointers to live locals.
        unsafe {
            create_vulkan_device(
                xr::Instance::from_raw(FAKE_INSTANCE),
                info,
                &mut vk_device,
                &mut vk_result,
                &std::cell::Cell::new(None),
            )
        }
    })
}

/// Runs `call` with a valid `XrVulkanDeviceCreateInfoKHR` enabling `extensions`.
fn with_vulkan_device_info<R>(
    extensions: &[&CStr],
    p_next: *const c_void,
    call: impl FnOnce(*const xr::VulkanDeviceCreateInfoKHR) -> R,
) -> R {
    let names: Vec<*const c_char> = extensions.iter().map(|e| e.as_ptr()).collect();
    let mut vk_info = ash::vk::DeviceCreateInfo::default().enabled_extension_names(&names);
    vk_info.p_next = p_next;
    let info = xr::VulkanDeviceCreateInfoKHR {
        ty: xr::StructureType::VULKAN_DEVICE_CREATE_INFO_KHR,
        next: ptr::null(),
        system_id: xr::SystemId::from_raw(1),
        create_flags: xr::VulkanDeviceCreateFlagsKHR::EMPTY,
        pfn_get_instance_proc_addr: Some(HOOK_GIPA.get()),
        vulkan_physical_device: ptr::null(),
        vulkan_create_info: ptr::from_ref(&vk_info).cast(),
        vulkan_allocator: FAKE_ALLOCATOR,
    };
    call(&info)
}

#[test]
fn null_vulkan_device_passes_through() {
    let _g = setup();
    let _chain = create_instance_with(&[c"XR_KHR_vulkan_enable2"]).2;
    assert_eq!(
        create_vulkan_instance_with(&[], ptr::null()),
        xr::Result::SUCCESS
    );
    assert_eq!(
        create_vulkan_device_with(&[], ptr::null()),
        xr::Result::SUCCESS
    );
    assert_eq!(vulkan_state(), VulkanXrState::VkEnable2InstanceAndDevice);
    let binding = null_vulkan_binding();
    let (ret, session) = create_session(ptr::from_ref(&binding).cast());
    assert_eq!(ret, xr::Result::SUCCESS);
    assert!(!has_kneeboard());
    end_frame_with_layers(session, &[ptr::null(); 2]);
}

#[test]
fn vulkan_session_creates_kneeboard() {
    use ash::vk::Handle;
    let _g = setup();
    let Some(dev) = crate::vulkan::tests::test_device() else {
        return;
    };
    let _chain = create_instance_with(&[c"XR_KHR_vulkan_enable2"]).2;
    // SAFETY: both are `vkGetInstanceProcAddr`'s signature.
    HOOK_GIPA.set(unsafe {
        std::mem::transmute::<ash::vk::PFN_vkGetInstanceProcAddr, xr::platform::VkGetInstanceProcAddr>(
            dev.get_instance_proc_addr,
        )
    });
    assert_eq!(
        create_vulkan_instance_with(&[], ptr::null()),
        xr::Result::SUCCESS
    );
    assert_eq!(
        create_vulkan_device_with(&[], ptr::null()),
        xr::Result::SUCCESS
    );
    // The device helper records `FAKE_ALLOCATOR`; the real device has none.
    with_vulkan(|v| v.allocator = ptr::null());
    let binding = xr::GraphicsBindingVulkanKHR {
        ty: xr::StructureType::GRAPHICS_BINDING_VULKAN_KHR,
        next: ptr::null(),
        instance: dev.instance.handle().as_raw() as usize as _,
        physical_device: dev.physical_device.as_raw() as usize as _,
        device: dev.device.handle().as_raw() as usize as _,
        queue_family_index: dev.queue_family_index,
        queue_index: 0,
    };
    let (ret, _session) = create_session(ptr::from_ref(&binding).cast());
    assert_eq!(ret, xr::Result::SUCCESS);
    assert!(has_kneeboard());
    // The kneeboard uses the device: it goes first.
    drop(take_kneeboard());
}

fn strings(v: &[std::ffi::CString]) -> Vec<&str> {
    v.iter().map(|s| s.to_str().unwrap()).collect()
}

#[test]
fn instance_hook_forwards_merged_extensions() {
    let _g = setup();
    let _chain = create_instance_with(&[c"XR_KHR_vulkan_enable2"]).2;
    let ret = create_vulkan_instance_with(
        &[c"VK_game_ext", c"VK_KHR_external_memory_capabilities"],
        FAKE_ALLOCATOR,
    );
    assert_eq!(ret, xr::Result::SUCCESS);
    assert_eq!(
        strings(&CALLS.with_borrow(|c| c.vk_instance_extensions.clone())),
        [
            "VK_game_ext",
            "VK_KHR_external_memory_capabilities",
            "VK_KHR_device_group_creation",
            "VK_KHR_get_physical_device_properties2",
            "VK_KHR_external_semaphore_capabilities",
        ]
    );
    with_vulkan(|vulkan| {
        assert_eq!(vulkan.state, VulkanXrState::VkEnable2Instance);
        assert_eq!(
            vulkan.get_instance_proc_addr.map(|f| f as usize),
            Some(fake_vk_get_instance_proc_addr as xr::platform::VkGetInstanceProcAddr as usize)
        );
        assert_eq!(vulkan.allocator.cast(), FAKE_ALLOCATOR);
    });
}

#[test]
fn device_hook_forwards_merged_extensions_and_features() {
    use ash::vk;
    let _g = setup();
    let _chain = create_instance_with(&[c"XR_KHR_vulkan_enable2"]).2;
    assert_eq!(
        create_vulkan_instance_with(&[], ptr::null()),
        xr::Result::SUCCESS
    );
    let mut vk12 = vk::PhysicalDeviceVulkan12Features::default();
    let features2 = vk::PhysicalDeviceFeatures2 {
        p_next: ptr::from_mut(&mut vk12).cast(),
        ..Default::default()
    };
    let ret = create_vulkan_device_with(
        &[c"VK_KHR_timeline_semaphore", c"VK_game_ext"],
        ptr::from_ref(&features2).cast(),
    );
    assert_eq!(ret, xr::Result::SUCCESS);
    let calls = CALLS.with_borrow(|c| (c.vk_device_extensions.clone(), c.vk_device_chain.clone()));
    let mut expected = vec!["VK_KHR_timeline_semaphore", "VK_game_ext"];
    expected.extend(
        crate::vulkan::create_info::SPRITE_BATCH_DEVICE_EXTENSIONS
            .iter()
            .map(|s| s.to_str().unwrap()),
    );
    expected.extend([
        "VK_KHR_bind_memory2",
        "VK_KHR_dedicated_allocation",
        "VK_KHR_external_memory",
        "VK_KHR_external_memory_win32",
        "VK_KHR_external_semaphore",
        "VK_KHR_external_semaphore_win32",
        "VK_KHR_get_memory_requirements2",
    ]);
    assert_eq!(strings(&calls.0), expected);
    // Dynamic rendering is prepended; the game's Vulkan 1.2 struct carries
    // descriptor indexing and timeline semaphores in place.
    assert_eq!(
        calls.1,
        [
            vk::StructureType::PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES,
            vk::StructureType::PHYSICAL_DEVICE_FEATURES_2,
            vk::StructureType::PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        ]
    );
    assert_eq!(
        [
            vk12.timeline_semaphore,
            vk12.descriptor_indexing,
            vk12.descriptor_binding_partially_bound,
            vk12.shader_sampled_image_array_non_uniform_indexing,
            vk12.runtime_descriptor_array,
        ],
        [vk::TRUE; 5]
    );
    assert_eq!(features2.p_next, ptr::from_mut(&mut vk12).cast());
    with_vulkan(|vulkan| {
        assert_eq!(vulkan.state, VulkanXrState::VkEnable2InstanceAndDevice);
        assert_eq!(vulkan.allocator.cast(), FAKE_ALLOCATOR);
    });
}

#[test]
fn device_hook_prepends_all_features_in_cpp_order() {
    use ash::vk;
    let _g = setup();
    let _chain = create_instance_with(&[c"XR_KHR_vulkan_enable2"]).2;
    assert_eq!(
        create_vulkan_instance_with(&[], ptr::null()),
        xr::Result::SUCCESS
    );
    assert_eq!(
        create_vulkan_device_with(&[], ptr::null()),
        xr::Result::SUCCESS
    );
    assert_eq!(
        CALLS.with_borrow(|c| c.vk_device_chain.clone()),
        [
            vk::StructureType::PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES,
            vk::StructureType::PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES,
            vk::StructureType::PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES,
        ]
    );
}

#[test]
fn device_hook_does_not_transition_on_failure() {
    let _g = setup();
    let _chain = create_instance_with(&[c"XR_KHR_vulkan_enable2"]).2;
    assert_eq!(
        create_vulkan_instance_with(&[], ptr::null()),
        xr::Result::SUCCESS
    );
    CALLS.with_borrow_mut(|c| c.vk_device_fail = true);
    assert_eq!(
        create_vulkan_device_with(&[], ptr::null()),
        xr::Result::ERROR_RUNTIME_FAILURE
    );
    assert_eq!(vulkan_state(), VulkanXrState::VkEnable2Instance);
    // Nor records the allocator.
    assert!(with_vulkan(|v| v.allocator.is_null()));
}

/// G5: VR re-entry (destroy the XR instance, create another) starts the Vulkan
/// state over, so the new instance is hooked like the first.
#[test]
fn vulkan_instance_after_destroy_works() {
    let _g = setup();
    let _chain = create_instance_with(&[c"XR_KHR_vulkan_enable2"]).2;
    assert_eq!(
        create_vulkan_instance_with(&[], FAKE_ALLOCATOR),
        xr::Result::SUCCESS
    );
    let first = CALLS.with_borrow_mut(|c| std::mem::take(&mut c.vk_instance_extensions));
    assert!(!first.is_empty());
    // SAFETY: plain handle.
    let ret = unsafe { xr_destroy_instance(xr::Instance::from_raw(FAKE_INSTANCE)) };
    assert_eq!(ret, xr::Result::SUCCESS);

    let _chain = create_instance_with(&[c"XR_KHR_vulkan_enable2"]).2;
    assert_eq!(vulkan_state(), VulkanXrState::NoVkEnable2);
    assert!(with_vulkan(|v| v.allocator.is_null()));
    assert_eq!(
        create_vulkan_instance_with(&[], ptr::null()),
        xr::Result::SUCCESS
    );
    assert_eq!(
        CALLS.with_borrow(|c| c.vk_instance_extensions.clone()),
        first
    );
    assert_eq!(vulkan_state(), VulkanXrState::VkEnable2Instance);
    assert!(!disabled());
}

/// G5: a second Vulkan instance before the XR instance is destroyed is
/// forwarded unmodified; the first keeps its hooks, so the layer stays enabled.
#[test]
fn overlapping_vulkan_instances_disable_only_the_new_one() {
    let _g = setup();
    let _chain = create_instance_with(&[c"XR_KHR_vulkan_enable2"]).2;
    let (ret, first) = call_hook("xrCreateVulkanInstanceKHR");
    assert_eq!(ret, xr::Result::SUCCESS);
    assert_ne!(forwarded(), [("xrCreateVulkanInstanceKHR", first)]);

    let (ret, second) = call_hook("xrCreateVulkanInstanceKHR");
    assert_eq!(ret, xr::Result::SUCCESS);
    assert_eq!(forwarded(), [("xrCreateVulkanInstanceKHR", second)]);
    assert!(CALLS.with_borrow(|c| c.vk_instance_extensions.is_empty()));
    assert_eq!(vulkan_state(), VulkanXrState::VkEnable2Instance);
    assert!(!disabled());

    // The first instance's device is still hooked.
    let (ret, device) = call_hook("xrCreateVulkanDeviceKHR");
    assert_eq!(ret, xr::Result::SUCCESS);
    assert_ne!(forwarded(), [("xrCreateVulkanDeviceKHR", device)]);
    assert_eq!(vulkan_state(), VulkanXrState::VkEnable2InstanceAndDevice);
}

/// R5: calls the device hook out of sequence; it must forward the game's own
/// create info and disable the layer, leaving the state as it was.
fn expect_device_forwarded_unmodified_and_disabled(state: VulkanXrState) {
    forwarded();
    CALLS.with_borrow_mut(|c| c.vk_device_extensions.clear());
    let (ret, info) = call_hook("xrCreateVulkanDeviceKHR");
    assert_eq!(ret, xr::Result::SUCCESS);
    assert_eq!(forwarded(), [("xrCreateVulkanDeviceKHR", info)]);
    assert!(
        CALLS.with_borrow(|c| c.vk_device_extensions.is_empty() && c.vk_device_chain.is_empty())
    );
    assert!(disabled());
    assert_eq!(vulkan_state(), state);
}

/// Quirk kept from C++: the instance hook records and transitions even when the
/// next layer's `xrCreateVulkanInstanceKHR` fails.
#[test]
fn instance_hook_transitions_even_when_next_fails() {
    let _g = setup();
    let _chain = create_instance_with(&[c"XR_KHR_vulkan_enable2"]).2;
    CALLS.with_borrow_mut(|c| c.vk_instance_fail = true);
    assert_eq!(
        create_vulkan_instance_with(&[], ptr::null()),
        xr::Result::ERROR_RUNTIME_FAILURE
    );
    assert_eq!(vulkan_state(), VulkanXrState::VkEnable2Instance);
}

#[test]
fn second_vulkan_device_forwards_and_disables() {
    let _g = setup();
    let _chain = create_instance_with(&[c"XR_KHR_vulkan_enable2"]).2;
    assert_eq!(
        create_vulkan_instance_with(&[], ptr::null()),
        xr::Result::SUCCESS
    );
    assert_eq!(
        create_vulkan_device_with(&[], ptr::null()),
        xr::Result::SUCCESS
    );
    expect_device_forwarded_unmodified_and_disabled(VulkanXrState::VkEnable2InstanceAndDevice);
}

#[test]
fn device_before_instance_forwards_and_disables() {
    let _g = setup();
    let _chain = create_instance_with(&[c"XR_KHR_vulkan_enable2"]).2;
    expect_device_forwarded_unmodified_and_disabled(VulkanXrState::NoVkEnable2);
}

#[test]
fn hooked_functions_resolve_to_the_layer() {
    let _g = setup();
    let _chain = create_instance().2;
    let mut f: Option<pfn::VoidFunction> = None;
    // SAFETY: valid pointers to live locals.
    let ret =
        unsafe { xr_get_instance_proc_addr(xr::Instance::NULL, c"xrEndFrame".as_ptr(), &mut f) };
    assert_eq!(ret, xr::Result::SUCCESS);
    assert_eq!(
        f.map(|f| f as usize),
        Some(xr_end_frame as pfn::EndFrame as usize)
    );
}

fn d3d11_binding() -> (
    xr::GraphicsBindingD3D11KHR,
    impl Sized, // Keeps the WARP device and context alive.
) {
    let (device, ctx) = crate::d3d11::tests::warp();
    let binding = xr::GraphicsBindingD3D11KHR {
        ty: xr::StructureType::GRAPHICS_BINDING_D3D11_KHR,
        next: ptr::null(),
        device: windows::core::Interface::as_raw(&device),
    };
    (binding, (device, ctx))
}

#[test]
fn second_session_returns_limit_reached() {
    let _g = setup();
    let _chain = create_instance().2;
    let (binding, _keep) = d3d11_binding();
    let (ret, session) = create_session(ptr::from_ref(&binding).cast());
    assert_eq!(ret, xr::Result::SUCCESS);
    assert!(has_kneeboard());
    // The LOCAL and VIEW reference spaces.
    assert_eq!(CALLS.with_borrow(|c| c.create_space), 2);

    // C++ forwards first, then refuses.
    let (ret, _) = create_session(ptr::from_ref(&binding).cast());
    assert_eq!(ret, xr::Result::ERROR_LIMIT_REACHED);
    assert_eq!(CALLS.with_borrow(|c| c.create_session), 2);

    // SAFETY: plain handle.
    assert_eq!(unsafe { xr_destroy_session(session) }, xr::Result::SUCCESS);
    assert!(!has_kneeboard());
    assert_eq!(CALLS.with_borrow(|c| c.destroy_session), 1);
    // Dropping the kneeboard destroyed both spaces (no swapchain was created).
    assert_eq!(CALLS.with_borrow(|c| c.destroy_space), 2);
}

#[test]
fn shm_names_use_identity() {
    assert_eq!(
        crate::identity::shm_names(),
        okb_shm::Names::new(
            "com.openkneeboard",
            okb_shm::Version {
                major: 1,
                minor: 13,
                patch: 0,
                build: 0
            }
        )
    );
}

fn forwarded() -> Vec<(&'static str, usize)> {
    CALLS.with_borrow_mut(|c| std::mem::take(&mut c.forwarded))
}

fn disabled() -> bool {
    DISABLED.load(std::sync::atomic::Ordering::Relaxed)
}

/// Calls the hooked entry point `name` with valid arguments; returns its
/// result and the first pointer or handle argument the game passed.
fn call_hook(name: &str) -> (xr::Result, usize) {
    let instance = xr::Instance::from_raw(FAKE_INSTANCE);
    let (mut vk_handle, mut vk_result) = (ptr::null(), 0);
    match name {
        "xrCreateSession" => {
            let info = xr::SessionCreateInfo {
                ty: xr::StructureType::SESSION_CREATE_INFO,
                next: ptr::null(),
                create_flags: xr::SessionCreateFlags::EMPTY,
                system_id: xr::SystemId::from_raw(1),
            };
            let mut session = xr::Session::NULL;
            // SAFETY: valid pointers to live locals.
            let ret = unsafe { xr_create_session(instance, &info, &mut session) };
            (ret, ptr::from_ref(&info) as usize)
        }
        "xrDestroySession" => {
            // SAFETY: plain handle.
            let ret = unsafe { xr_destroy_session(xr::Session::from_raw(7)) };
            (ret, 7)
        }
        "xrDestroyInstance" => {
            // SAFETY: plain handle.
            let ret = unsafe { xr_destroy_instance(instance) };
            (ret, FAKE_INSTANCE as usize)
        }
        "xrEndFrame" => {
            let info = xr::FrameEndInfo {
                ty: xr::StructureType::FRAME_END_INFO,
                next: ptr::null(),
                display_time: xr::Time::from_nanos(1),
                environment_blend_mode: xr::EnvironmentBlendMode::OPAQUE,
                layer_count: 0,
                layers: ptr::null(),
            };
            // SAFETY: valid pointer to a live local.
            let ret = unsafe { xr_end_frame(xr::Session::from_raw(7), &info) };
            (ret, ptr::from_ref(&info) as usize)
        }
        "xrCreateVulkanInstanceKHR" => with_vulkan_instance_info(&[], ptr::null(), |info| {
            // SAFETY: valid pointers to live locals.
            let ret = unsafe {
                xr_create_vulkan_instance_khr(instance, info, &mut vk_handle, &mut vk_result)
            };
            (ret, info as usize)
        }),
        "xrCreateVulkanDeviceKHR" => with_vulkan_device_info(&[], ptr::null(), |info| {
            // SAFETY: valid pointers to live locals.
            let ret = unsafe {
                xr_create_vulkan_device_khr(instance, info, &mut vk_handle, &mut vk_result)
            };
            (ret, info as usize)
        }),
        "xrGetInstanceProcAddr" => {
            let name = c"xrLocateSpace";
            let mut f = None;
            // SAFETY: valid pointers to live locals.
            let ret = unsafe { xr_get_instance_proc_addr(instance, name.as_ptr(), &mut f) };
            assert!(f.is_some());
            (ret, name.as_ptr() as usize)
        }
        _ => unreachable!("{name}"),
    }
}

/// R2: a panic disables the layer and forwards the game's call exactly once,
/// with the game's own arguments; the process stays up.
#[test]
fn panic_in_each_entry_point_forwards() {
    for name in [
        "xrCreateSession",
        "xrDestroySession",
        "xrDestroyInstance",
        "xrEndFrame",
        "xrCreateVulkanInstanceKHR",
        "xrCreateVulkanDeviceKHR",
        "xrGetInstanceProcAddr",
    ] {
        let _g = setup();
        let _chain = create_instance_with(&[c"XR_KHR_vulkan_enable2"]).2;
        forwarded();
        crate::fault::inject(name);
        let (ret, arg) = call_hook(name);
        assert_eq!(ret, xr::Result::SUCCESS, "{name}");
        assert_eq!(forwarded(), [(name, arg)], "{name}");
        assert!(disabled(), "{name}");
    }
}

#[test]
fn disabled_layer_forwards_everything() {
    let _g = setup();
    let _chain = create_instance().2;
    let (binding, _keep) = d3d11_binding();
    let (ret, session) = create_session(ptr::from_ref(&binding).cast());
    assert_eq!(ret, xr::Result::SUCCESS);
    assert!(has_kneeboard());

    crate::fault::inject("xrEndFrame");
    let game_layer: *const xr::CompositionLayerBaseHeader = ptr::without_provenance(0x10);
    for _ in 0..3 {
        CALLS.with_borrow_mut(|c| c.end_frame.clear());
        end_frame_with_layers(session, &[game_layer]);
    }
    assert!(disabled());

    // The hooks now resolve to the next layer's own functions.
    let (ret, f) = resolve(c"xrEndFrame");
    assert_eq!(ret, xr::Result::SUCCESS);
    assert_ne!(f, Some(xr_end_frame as pfn::EndFrame as usize));

    // Destroying the session forwards without touching the kneeboard.
    forwarded();
    // SAFETY: plain handle.
    assert_eq!(unsafe { xr_destroy_session(session) }, xr::Result::SUCCESS);
    assert_eq!(
        forwarded(),
        [("xrDestroySession", session.into_raw() as usize)]
    );
    assert_eq!(CALLS.with_borrow(|c| c.destroy_space), 0);
}

#[test]
fn new_instance_clears_disabled() {
    let _g = setup();
    let _chain = create_instance().2;
    let (binding, _keep) = d3d11_binding();
    let (ret, session) = create_session(ptr::from_ref(&binding).cast());
    assert_eq!(ret, xr::Result::SUCCESS);
    crate::fault::inject("xrDestroySession");
    // SAFETY: plain handle.
    assert_eq!(unsafe { xr_destroy_session(session) }, xr::Result::SUCCESS);
    assert!(disabled());

    let _chain = create_instance().2;
    assert!(!disabled());
    assert_eq!(
        resolve(c"xrEndFrame"),
        (
            xr::Result::SUCCESS,
            Some(xr_end_frame as pfn::EndFrame as usize)
        )
    );
    // The disabled instance's kneeboard is leaked, not dropped, and does not
    // block the new instance's session.
    assert!(!has_kneeboard());
    assert_eq!(CALLS.with_borrow(|c| c.destroy_space), 0);
    let (ret, _session) = create_session(ptr::from_ref(&binding).cast());
    assert_eq!(ret, xr::Result::SUCCESS);
    assert!(has_kneeboard());
}

#[test]
fn poisoned_state_lock_forwards() {
    let _g = setup();
    let _chain = create_instance().2;
    let _ = std::thread::spawn(|| {
        let _state = STATE.lock().unwrap();
        panic!("poisons STATE");
    })
    .join();
    assert!(STATE.is_poisoned());
    end_frame_with_layers(xr::Session::from_raw(1), &[ptr::null(); 2]);
}

/// A panic in the kneeboard's frame work leaks the kneeboard (no GPU teardown
/// in an unknown state) and forwards the game's original frame.
#[test]
fn panic_in_end_frame_forgets_kneeboard() {
    let _g = setup();
    let _chain = create_instance().2;
    let (binding, _keep) = d3d11_binding();
    let (ret, session) = create_session(ptr::from_ref(&binding).cast());
    assert_eq!(ret, xr::Result::SUCCESS);
    assert!(has_kneeboard());

    crate::fault::inject("Kneeboard::end_frame");
    let game_layer: *const xr::CompositionLayerBaseHeader = ptr::without_provenance(0x10);
    end_frame_with_layers(session, &[game_layer]);
    assert!(disabled());
    assert!(!has_kneeboard());
    // `Kneeboard::drop` destroys both spaces: it never ran.
    assert_eq!(CALLS.with_borrow(|c| c.destroy_space), 0);
}

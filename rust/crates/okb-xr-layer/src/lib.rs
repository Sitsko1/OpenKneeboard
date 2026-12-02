//! OpenKneeboard OpenXR API layer: loader negotiation, `xrGetInstanceProcAddr`
//! hooks and instance/session lifecycle, ported from
//! `src/injectables/OpenXRKneeboard.cpp`.
//!
//! The FFI items here carry their own `#[allow(unsafe_code)]`; modules that
//! must not use `unsafe` opt out with `#![forbid(unsafe_code)]`.

/// Casts a hook or fake to `PFN_xrVoidFunction`, as `xrGetInstanceProcAddr`
/// returns it.
macro_rules! void_fn {
    ($f:expr, $ty:ty) => {
        // SAFETY: function pointer to function pointer of the same ABI; the
        // caller casts it back to `$ty` before calling it.
        Some(unsafe { std::mem::transmute::<$ty, pfn::VoidFunction>($f) })
    };
}

pub mod compose;
pub mod d3d11;
pub mod d3d12;
mod graphics;
pub mod identity;
mod kneeboard;
mod next;
mod sprite_batch_layout;
mod swapchain;
#[cfg(test)]
mod test_support;
#[cfg(test)]
mod tests;
mod vulkan;

use std::ffi::{CStr, c_char, c_void};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::ptr;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Mutex, OnceLock};

use ash::vk;
use openxr_sys as xr;
use windows_sys::Win32::System::Diagnostics::Debug::OutputDebugStringW;
use windows_sys::Win32::System::LibraryLoader::{GetProcAddress, LoadLibraryW};
use xr::pfn;

use identity::{LAYER_DESCRIPTION, LAYER_IMPL_VERSION, LAYER_NAME};
pub(crate) use next::Next;
use vulkan::create_info;

/// `XR_CURRENT_API_VERSION` of the OpenXR SDK the C++ layer is built with
/// (release-1.0.25, `third-party/openxr.cmake`), not openxr-sys's newer one.
const XR_CURRENT_API_VERSION: xr::Version = xr::Version::new(1, 0, 25);
const XR_CURRENT_LOADER_API_LAYER_VERSION: u32 = 1;

const _: () = assert!(LAYER_NAME.len() <= xr::MAX_API_LAYER_NAME_SIZE);
const _: () = assert!(LAYER_DESCRIPTION.len() <= xr::MAX_API_LAYER_DESCRIPTION_SIZE);

/// The session's kneeboard, held in [`STATE`].
///
/// Hooks never hold the [`STATE`] lock while calling into the next layer or
/// runtime (which may call back into this layer's `xrGetInstanceProcAddr`):
/// `xrEndFrame` takes the kneeboard out, runs it unlocked, and puts it back;
/// `xrCreateSession` builds it unlocked; the destroy hooks take it out and
/// drop it unlocked.
pub(crate) enum SessionKneeboard {
    D3d11(kneeboard::Kneeboard<d3d11::D3d11Graphics>),
    D3d12(kneeboard::Kneeboard<d3d12::D3d12Graphics>),
    /// Boxed: its `ash` dispatch tables make it far larger than the D3D variants.
    Vulkan(Box<kneeboard::Kneeboard<vulkan::VulkanGraphics>>),
}

impl SessionKneeboard {
    fn end_frame(&mut self, session: xr::Session, info: *const xr::FrameEndInfo) -> xr::Result {
        match self {
            Self::D3d11(kneeboard) => kneeboard.end_frame(session, info),
            Self::D3d12(kneeboard) => kneeboard.end_frame(session, info),
            Self::Vulkan(kneeboard) => kneeboard.end_frame(session, info),
        }
    }
}

// SAFETY: `ShmClient` (`Rc`, boxed callback), the COM interfaces, the D3D12
// `UploadRing`'s mapped `*mut u8`, and the Vulkan `SpriteBatch`'s mapped buffer pointers
// are not `Send`. Every variant owns its whole `Rc` graph and its COM interfaces: every
// `Rc` clone and the boxed callback live inside it, so moving the whole value to another
// thread cannot leave a clone behind on the old one. The mapped upload-heap and Vulkan
// buffer pointers, the owned event `HANDLE`s, the Vulkan handles and the game's
// `VkAllocationCallbacks` copy are process-wide, so they stay valid on any thread
// (Vulkan only requires external synchronization, which the access below gives).
// Access is serialized: either under the `STATE` lock, or by taking the value out of
// `STATE` so only one thread holds it. That matters
// because the OpenXR spec only requires external synchronization, so
// `xrDestroySession` may arrive on a thread other than the frame thread. (The
// take-out/put-back limit is noted in `xr_end_frame`.)
#[allow(unsafe_code)]
unsafe impl Send for SessionKneeboard {}

pub(crate) struct LayerState {
    pub(crate) next: Next,
    pub(crate) runtime_name: String,
    pub(crate) kneeboard: Option<SessionKneeboard>,
}

pub(crate) static STATE: Mutex<Option<LayerState>> = Mutex::new(None);

/// C++ `VulkanXRStates`.
#[derive(Clone, Copy, PartialEq, Debug)]
pub(crate) enum VulkanXrState {
    NoVkEnable2,
    VkEnable2Instance,
    VkEnable2InstanceAndDevice,
}

/// C++ `VulkanXRState()`, `gPFN_vkGetInstanceProcAddr` and `gVKAllocator`.
pub(crate) struct VulkanGlobals {
    state: VulkanXrState,
    get_instance_proc_addr: Option<vk::PFN_vkGetInstanceProcAddr>,
    allocator: *const vk::AllocationCallbacks<'static>,
}

impl VulkanGlobals {
    pub(crate) const fn new() -> Self {
        Self {
            state: VulkanXrState::NoVkEnable2,
            get_instance_proc_addr: None,
            allocator: ptr::null(),
        }
    }
}

// SAFETY: `allocator` is the game's `VkAllocationCallbacks`, which Vulkan
// requires to stay valid and usable from any thread for the objects created
// with it; this layer only stores and passes the pointer on.
#[allow(unsafe_code)]
unsafe impl Send for VulkanGlobals {}

/// Process-wide and never reset, unlike [`STATE`]: a quirk kept from C++
/// (whose TODO says these belong to the instance), so a second Vulkan instance
/// or device creation terminates.
pub(crate) static VULKAN: Mutex<VulkanGlobals> = Mutex::new(VulkanGlobals::new());

/// C++ `gHaveXR_KHR_vulkan_enable2`.
pub(crate) static HAVE_VULKAN_ENABLE2: AtomicBool = AtomicBool::new(false);

#[allow(unsafe_code)]
fn log(message: &str) {
    let wide: Vec<u16> = format!("OpenKneeboard-OpenXR-Rust: {message}\n")
        .encode_utf16()
        .chain([0])
        .collect();
    // SAFETY: NUL-terminated UTF-16 string that outlives the call.
    unsafe { OutputDebugStringW(wide.as_ptr()) };
}

/// Runs an entry point's body. A panic terminates the process, like the C++
/// layer's `fatal()`; it never unwinds into the loader.
fn guard<R>(body: impl FnOnce() -> R) -> R {
    catch_unwind(AssertUnwindSafe(body)).unwrap_or_else(|_| std::process::abort())
}

/// C++ `Next()`; called before `xrCreateApiLayerInstance` C++ dereferences
/// null, so this panics (and so aborts).
fn next() -> Next {
    STATE
        .lock()
        .unwrap()
        .as_ref()
        .expect("OpenXR call before xrCreateApiLayerInstance")
        .next
}

fn failed(result: xr::Result) -> bool {
    result.into_raw() < 0
}

/// A fixed-size, NUL-padded OpenXR string.
fn bounded(chars: &[c_char]) -> String {
    let bytes: Vec<u8> = chars
        .iter()
        .take_while(|&&c| c != 0)
        .map(|&c| c as u8)
        .collect();
    String::from_utf8_lossy(&bytes).into_owned()
}

fn copy_str(dst: &mut [c_char], src: &str) {
    for (d, s) in dst.iter_mut().zip(src.bytes()) {
        *d = s as c_char;
    }
}

#[allow(unsafe_code)]
pub(crate) unsafe extern "system" fn xr_create_session(
    instance: xr::Instance,
    create_info: *const xr::SessionCreateInfo,
    session: *mut xr::Session,
) -> xr::Result {
    guard(|| {
        let next = next();
        let mut props = xr::InstanceProperties {
            ty: xr::StructureType::INSTANCE_PROPERTIES,
            next: ptr::null_mut(),
            runtime_version: xr::Version::new(0, 0, 0),
            runtime_name: [0; xr::MAX_RUNTIME_NAME_SIZE],
        };
        // SAFETY: valid out-struct. The result is ignored, as in C++.
        unsafe {
            next.get_instance_properties
                .expect("xrGetInstanceProperties")(instance, &mut props)
        };
        let runtime_name = bounded(&props.runtime_name);
        log(&format!(
            "In xrCreateSession with OpenXR runtime: '{runtime_name}' v{}",
            props.runtime_version
        ));
        STATE
            .lock()
            .unwrap()
            .as_mut()
            .expect("no instance")
            .runtime_name = runtime_name.clone();

        // SAFETY: the caller's arguments, passed through.
        let ret = unsafe {
            next.create_session.expect("xrCreateSession")(instance, create_info, session)
        };
        if failed(ret) {
            log(&format!("next xrCreateSession failed: {ret:?}"));
            return ret;
        }
        log("Next xrCreateSession succeeded");

        let has_kneeboard = STATE
            .lock()
            .unwrap()
            .as_ref()
            .expect("no instance")
            .kneeboard
            .is_some();
        if has_kneeboard {
            log("Already have a kneeboard, refusing to initialize twice");
            return xr::Result::ERROR_LIMIT_REACHED;
        }

        // SAFETY: the caller passes a valid `XrSessionCreateInfo` whose `next`
        // chain is made of valid `XrBaseInStructure`-prefixed structs, and the
        // session the next layer just created.
        unsafe {
            let find = |ty| {
                let mut p = (*create_info).next.cast::<xr::BaseInStructure>();
                while !p.is_null() && (*p).ty != ty {
                    p = (*p).next;
                }
                p
            };
            let system_id = (*create_info).system_id;
            let p = find(xr::StructureType::GRAPHICS_BINDING_D3D11_KHR);
            if !p.is_null() {
                let binding = &*p.cast::<xr::GraphicsBindingD3D11KHR>();
                if !binding.device.is_null() {
                    let kneeboard = kneeboard::Kneeboard::new(
                        &next,
                        instance,
                        system_id,
                        *session,
                        &runtime_name,
                        || d3d11::D3d11Graphics::new(binding),
                    );
                    set_kneeboard(SessionKneeboard::D3d11(kneeboard));
                    return ret;
                }
            }
            let p = find(xr::StructureType::GRAPHICS_BINDING_D3D12_KHR);
            if !p.is_null() {
                let binding = &*p.cast::<xr::GraphicsBindingD3D12KHR>();
                if !binding.device.is_null() {
                    let kneeboard = kneeboard::Kneeboard::new(
                        &next,
                        instance,
                        system_id,
                        *session,
                        &runtime_name,
                        || d3d12::D3d12Graphics::new(binding),
                    );
                    set_kneeboard(SessionKneeboard::D3d12(kneeboard));
                    return ret;
                }
            }

            let p = find(xr::StructureType::GRAPHICS_BINDING_VULKAN_KHR);
            if !p.is_null() {
                let binding = &*p.cast::<xr::GraphicsBindingVulkanKHR>();
                if let Some(kneeboard) =
                    vulkan_kneeboard(&next, instance, system_id, *session, &runtime_name, binding)
                {
                    set_kneeboard(SessionKneeboard::Vulkan(Box::new(kneeboard)));
                }
                return ret;
            }

            log("Unsupported graphics API");
            let mut p = create_info.cast::<xr::BaseInStructure>();
            while !p.is_null() {
                log(&format!("xrCreateSession next chain: {:?}", (*p).ty));
                p = (*p).next;
            }
        }
        ret
    })
}

/// C++ `LibVulkan()`: `vulkan-1.dll`, loaded on first use and kept loaded;
/// 0 if it is absent.
#[allow(unsafe_code)]
fn lib_vulkan() -> usize {
    static MODULE: OnceLock<usize> = OnceLock::new();
    *MODULE.get_or_init(|| {
        let name: Vec<u16> = "vulkan-1.dll\0".encode_utf16().collect();
        // SAFETY: a NUL-terminated wide string; the module is never freed.
        unsafe { LoadLibraryW(name.as_ptr()) as usize }
    })
}

/// The Vulkan part of C++ `xrCreateSession`: its checks, in order, then the
/// kneeboard. `None` where C++ returns without one.
#[allow(unsafe_code)]
fn vulkan_kneeboard(
    next: &Next,
    instance: xr::Instance,
    system_id: xr::SystemId,
    session: xr::Session,
    runtime_name: &str,
    binding: &xr::GraphicsBindingVulkanKHR,
) -> Option<kneeboard::Kneeboard<vulkan::VulkanGraphics>> {
    let mut vulkan = VULKAN.lock().unwrap();
    match vulkan.state {
        VulkanXrState::NoVkEnable2 => {
            log(
                "Got an XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR, but XR_KHR_vulkan_enable2 \
                 instance/device creation functions were not used; unsupported",
            );
            return None;
        }
        VulkanXrState::VkEnable2Instance => {
            log(
                "XR_KHR_vulkan_enable2 was used for instance creation, but not device; unsupported",
            );
            return None;
        }
        VulkanXrState::VkEnable2InstanceAndDevice => {
            log("GOOD: XR_KHR_vulkan_enable2 used for instance and device creation");
        }
    }
    if vulkan.get_instance_proc_addr.is_none() {
        log(
            "Found Vulkan, don't have an explicit vkGetInstanceProcAddr; looking for system \
             library.",
        );
        let module = lib_vulkan();
        if module != 0 {
            // SAFETY: a live module and a NUL-terminated name.
            let f =
                unsafe { GetProcAddress(module as _, c"vkGetInstanceProcAddr".as_ptr().cast()) };
            // SAFETY: `vkGetInstanceProcAddr` has this signature; the module is
            // kept loaded for the process.
            vulkan.get_instance_proc_addr = f.map(|f| unsafe {
                std::mem::transmute::<
                    unsafe extern "system" fn() -> isize,
                    vk::PFN_vkGetInstanceProcAddr,
                >(f)
            });
        }
        if vulkan.get_instance_proc_addr.is_some() {
            log("Found usable system vkGetInstanceProcAddr");
        } else {
            log("Didn't find usable system vkGetInstanceProcAddr");
            return None;
        }
    }
    if binding.device.is_null() {
        log("Found Vulkan, but did not find a device");
        return None;
    }
    if vulkan.allocator.is_null() {
        log("Launching Vulkan without a specified allocator");
    }
    let (get_instance_proc_addr, allocator) = (
        vulkan.get_instance_proc_addr.expect("checked above"),
        vulkan.allocator,
    );
    drop(vulkan);
    Some(kneeboard::Kneeboard::new(
        next,
        instance,
        system_id,
        session,
        runtime_name,
        || vulkan::VulkanGraphics::new(binding, get_instance_proc_addr, allocator),
    ))
}

fn set_kneeboard(kneeboard: SessionKneeboard) {
    STATE
        .lock()
        .unwrap()
        .as_mut()
        .expect("no instance")
        .kneeboard = Some(kneeboard);
}

/// Takes the kneeboard out of [`STATE`]; dropping it (which calls the next
/// layer) happens after the lock is released.
fn take_kneeboard() -> (Next, Option<SessionKneeboard>) {
    let mut state = STATE.lock().unwrap();
    let state = state
        .as_mut()
        .expect("OpenXR call before xrCreateApiLayerInstance");
    (state.next, state.kneeboard.take())
}

/// Records a non-null `pfnGetInstanceProcAddr` and `vulkanAllocator`, then
/// moves [`VULKAN`] from `from` to `to`, panicking like C++
/// `StateMachine::Transition`'s `fatal` when it is in another state.
#[allow(unsafe_code)]
fn record_vulkan(
    get_instance_proc_addr: Option<xr::platform::VkGetInstanceProcAddr>,
    allocator: *const c_void,
    from: VulkanXrState,
    to: VulkanXrState,
) {
    let mut vulkan = VULKAN.lock().unwrap();
    if let Some(f) = get_instance_proc_addr {
        // SAFETY: both are `vkGetInstanceProcAddr`'s signature; `VkInstance`
        // is a pointer-sized handle either way.
        vulkan.get_instance_proc_addr = Some(unsafe {
            std::mem::transmute::<xr::platform::VkGetInstanceProcAddr, vk::PFN_vkGetInstanceProcAddr>(
                f,
            )
        });
    }
    if !allocator.is_null() {
        vulkan.allocator = allocator.cast();
    }
    let state = vulkan.state;
    if state != from {
        drop(vulkan);
        panic!("Unexpected state {state:?}; expected {from:?} -> {to:?}");
    }
    vulkan.state = to;
}

/// A Vulkan create info's extension names.
///
/// # Safety
/// `count` valid NUL-terminated names at `names`, outliving `'a`.
#[allow(unsafe_code)]
unsafe fn vk_extension_names<'a>(count: u32, names: *const *const c_char) -> Vec<&'a CStr> {
    (0..count as usize)
        // SAFETY: the caller guarantees `count` valid names.
        .map(|i| unsafe { CStr::from_ptr(*names.add(i)) })
        .collect()
}

/// Body of [`xr_create_vulkan_instance_khr`], callable without `guard`.
///
/// # Safety
/// `create_info` is a valid `XrVulkanInstanceCreateInfoKHR` wrapping a valid
/// `VkInstanceCreateInfo`; the other arguments are passed through.
#[allow(unsafe_code)]
pub(crate) unsafe fn create_vulkan_instance(
    instance: xr::Instance,
    create_info: *const xr::VulkanInstanceCreateInfoKHR,
    vulkan_instance: *mut xr::platform::VkInstance,
    vulkan_result: *mut xr::platform::VkResult,
) -> xr::Result {
    log("xrCreateVulkanInstanceKHR()");
    // SAFETY: the caller guarantees both structs.
    let (orig, game) = unsafe {
        let orig = &*create_info;
        (
            orig,
            &*orig.vulkan_create_info.cast::<vk::InstanceCreateInfo>(),
        )
    };
    let names = create_info::merged_extensions(
        // SAFETY: the game passes `enabledExtensionCount` valid names.
        &unsafe {
            vk_extension_names(
                game.enabled_extension_count,
                game.pp_enabled_extension_names,
            )
        },
        &[
            create_info::SPRITE_BATCH_INSTANCE_EXTENSIONS,
            create_info::SHM_INSTANCE_EXTENSIONS,
        ],
    );
    let name_ptrs: Vec<*const c_char> = names.iter().map(|n| n.as_ptr()).collect();
    let mut vk_info = *game;
    vk_info.enabled_extension_count = name_ptrs.len() as u32;
    vk_info.pp_enabled_extension_names = name_ptrs.as_ptr();
    let mut info = *orig;
    info.vulkan_create_info = ptr::from_ref(&vk_info).cast();

    let create = next()
        .create_vulkan_instance_khr
        .expect("xrCreateVulkanInstanceKHR");
    // SAFETY: the caller's arguments, with `info` pointing at `vk_info`, which
    // with the names it points at outlives the call.
    let ret = unsafe { create(instance, &info, vulkan_instance, vulkan_result) };

    // C++ records and transitions even when the call failed.
    record_vulkan(
        info.pfn_get_instance_proc_addr,
        info.vulkan_allocator,
        VulkanXrState::NoVkEnable2,
        VulkanXrState::VkEnable2Instance,
    );
    ret
}

/// Body of [`xr_create_vulkan_device_khr`], callable without `guard`.
///
/// # Safety
/// `create_info` is a valid `XrVulkanDeviceCreateInfoKHR` wrapping a valid
/// `VkDeviceCreateInfo` whose `pNext` chain is made of valid, writable
/// structs; the other arguments are passed through.
#[allow(unsafe_code)]
pub(crate) unsafe fn create_vulkan_device(
    instance: xr::Instance,
    create_info: *const xr::VulkanDeviceCreateInfoKHR,
    vulkan_device: *mut xr::platform::VkDevice,
    vulkan_result: *mut xr::platform::VkResult,
) -> xr::Result {
    use create_info::FeaturePatch;

    log("xrCreateVulkanDeviceKHR()");
    // SAFETY: the caller guarantees both structs.
    let (orig, game) = unsafe {
        let orig = &*create_info;
        (
            orig,
            &*orig.vulkan_create_info.cast::<vk::DeviceCreateInfo>(),
        )
    };
    let names = create_info::merged_extensions(
        // SAFETY: the game passes `enabledExtensionCount` valid names.
        &unsafe {
            vk_extension_names(
                game.enabled_extension_count,
                game.pp_enabled_extension_names,
            )
        },
        &[
            create_info::SPRITE_BATCH_DEVICE_EXTENSIONS,
            create_info::SHM_DEVICE_EXTENSIONS,
        ],
    );
    let name_ptrs: Vec<*const c_char> = names.iter().map(|n| n.as_ptr()).collect();
    let mut vk_info = *game;
    vk_info.enabled_extension_count = name_ptrs.len() as u32;
    vk_info.pp_enabled_extension_names = name_ptrs.as_ptr();

    // Like C++ (through `const_cast`), features go into the game's own structs
    // where present; otherwise our structs are prepended.
    let mut chain: Vec<*mut vk::BaseOutStructure> = Vec::new();
    let mut p = game.p_next.cast::<vk::BaseOutStructure>().cast_mut();
    while !p.is_null() {
        chain.push(p);
        // SAFETY: the caller guarantees a valid chain.
        p = unsafe { (*p).p_next };
    }
    // SAFETY: every entry is a valid chain struct.
    let types: Vec<vk::StructureType> = chain.iter().map(|&p| unsafe { (*p).s_type }).collect();
    let mut descriptor_indexing = vk::PhysicalDeviceDescriptorIndexingFeatures::default();
    let mut dynamic_rendering = vk::PhysicalDeviceDynamicRenderingFeatures::default();
    let mut timeline = vk::PhysicalDeviceTimelineSemaphoreFeatures::default();

    // `SpriteBatch::DeviceCreateInfo` first, then `SHM::Vulkan::DeviceCreateInfo`,
    // so the final chain is timeline -> dynamic rendering -> descriptor indexing
    // -> the game's.
    match create_info::descriptor_indexing_patch(&types) {
        FeaturePatch::SetInPlace { indices } => {
            for i in indices {
                // SAFETY: the sType says this is a `VkPhysicalDeviceVulkan12Features`.
                let it = unsafe { &mut *chain[i].cast::<vk::PhysicalDeviceVulkan12Features>() };
                it.descriptor_indexing = vk::TRUE;
                it.descriptor_binding_partially_bound = vk::TRUE;
                it.shader_sampled_image_array_non_uniform_indexing = vk::TRUE;
                it.runtime_descriptor_array = vk::TRUE;
            }
        }
        FeaturePatch::Prepend => {
            descriptor_indexing.descriptor_binding_partially_bound = vk::TRUE;
            descriptor_indexing.shader_sampled_image_array_non_uniform_indexing = vk::TRUE;
            descriptor_indexing.runtime_descriptor_array = vk::TRUE;
            descriptor_indexing.p_next = vk_info.p_next.cast_mut();
            vk_info.p_next = ptr::from_mut(&mut descriptor_indexing).cast();
        }
    }
    match create_info::dynamic_rendering_patch(&types) {
        FeaturePatch::SetInPlace { indices } => {
            for i in indices {
                // SAFETY: the sType names the struct, and both carry `dynamicRendering`.
                unsafe {
                    if types[i] == vk::StructureType::PHYSICAL_DEVICE_VULKAN_1_3_FEATURES {
                        (*chain[i].cast::<vk::PhysicalDeviceVulkan13Features>())
                            .dynamic_rendering = vk::TRUE;
                    } else {
                        (*chain[i].cast::<vk::PhysicalDeviceDynamicRenderingFeatures>())
                            .dynamic_rendering = vk::TRUE;
                    }
                }
            }
        }
        FeaturePatch::Prepend => {
            dynamic_rendering.dynamic_rendering = vk::TRUE;
            dynamic_rendering.p_next = vk_info.p_next.cast_mut();
            vk_info.p_next = ptr::from_mut(&mut dynamic_rendering).cast();
        }
    }
    match create_info::timeline_semaphore_patch(&types) {
        FeaturePatch::SetInPlace { indices } => {
            for i in indices {
                // SAFETY: the sType names the struct, and both carry `timelineSemaphore`.
                unsafe {
                    if types[i] == vk::StructureType::PHYSICAL_DEVICE_VULKAN_1_2_FEATURES {
                        (*chain[i].cast::<vk::PhysicalDeviceVulkan12Features>())
                            .timeline_semaphore = vk::TRUE;
                    } else {
                        (*chain[i].cast::<vk::PhysicalDeviceTimelineSemaphoreFeatures>())
                            .timeline_semaphore = vk::TRUE;
                    }
                }
            }
        }
        FeaturePatch::Prepend => {
            timeline.timeline_semaphore = vk::TRUE;
            timeline.p_next = vk_info.p_next.cast_mut();
            vk_info.p_next = ptr::from_mut(&mut timeline).cast();
        }
    }

    let mut info = *orig;
    info.vulkan_create_info = ptr::from_ref(&vk_info).cast();
    let create = next()
        .create_vulkan_device_khr
        .expect("xrCreateVulkanDeviceKHR");
    // SAFETY: the caller's arguments, with `info` pointing at `vk_info`, which
    // with the names and feature structs it points at outlives the call.
    let ret = unsafe { create(instance, &info, vulkan_device, vulkan_result) };
    if failed(ret) {
        return ret;
    }
    record_vulkan(
        info.pfn_get_instance_proc_addr,
        info.vulkan_allocator,
        VulkanXrState::VkEnable2Instance,
        VulkanXrState::VkEnable2InstanceAndDevice,
    );
    ret
}

#[allow(unsafe_code)]
pub(crate) unsafe extern "system" fn xr_create_vulkan_instance_khr(
    instance: xr::Instance,
    create_info: *const xr::VulkanInstanceCreateInfoKHR,
    vulkan_instance: *mut xr::platform::VkInstance,
    vulkan_result: *mut xr::platform::VkResult,
) -> xr::Result {
    // SAFETY: the caller's arguments, passed through.
    guard(|| unsafe {
        create_vulkan_instance(instance, create_info, vulkan_instance, vulkan_result)
    })
}

#[allow(unsafe_code)]
pub(crate) unsafe extern "system" fn xr_create_vulkan_device_khr(
    instance: xr::Instance,
    create_info: *const xr::VulkanDeviceCreateInfoKHR,
    vulkan_device: *mut xr::platform::VkDevice,
    vulkan_result: *mut xr::platform::VkResult,
) -> xr::Result {
    // SAFETY: the caller's arguments, passed through.
    guard(|| unsafe { create_vulkan_device(instance, create_info, vulkan_device, vulkan_result) })
}

#[allow(unsafe_code)]
pub(crate) unsafe extern "system" fn xr_destroy_session(session: xr::Session) -> xr::Result {
    guard(|| {
        // C++ deletes the kneeboard before forwarding.
        let (next, kneeboard) = take_kneeboard();
        drop(kneeboard);
        // SAFETY: the caller's handle, passed through.
        unsafe { next.destroy_session.expect("xrDestroySession")(session) }
    })
}

#[allow(unsafe_code)]
pub(crate) unsafe extern "system" fn xr_destroy_instance(instance: xr::Instance) -> xr::Result {
    guard(|| {
        // C++ deletes the kneeboard before forwarding.
        let (next, kneeboard) = take_kneeboard();
        drop(kneeboard);
        // SAFETY: the caller's handle, passed through.
        unsafe { next.destroy_instance.expect("xrDestroyInstance")(instance) }
    })
}

#[allow(unsafe_code)]
pub(crate) unsafe extern "system" fn xr_end_frame(
    session: xr::Session,
    frame_end_info: *const xr::FrameEndInfo,
) -> xr::Result {
    guard(|| {
        let (next, kneeboard) = take_kneeboard();
        let Some(mut kneeboard) = kneeboard else {
            // SAFETY: the caller's arguments, passed through.
            return unsafe { next.end_frame.expect("xrEndFrame")(session, frame_end_info) };
        };
        let ret = kneeboard.end_frame(session, frame_end_info);
        // ponytail: assumes no destroy/create re-enters during xrEndFrame (C++'s
        // single frame thread); a re-entrant destroy would be undone here.
        STATE
            .lock()
            .unwrap()
            .as_mut()
            .expect("no instance")
            .kneeboard = Some(kneeboard);
        ret
    })
}

#[allow(unsafe_code)]
pub(crate) unsafe extern "system" fn xr_enumerate_api_layer_properties(
    property_capacity_input: u32,
    property_count_output: *mut u32,
    properties: *mut xr::ApiLayerProperties,
) -> xr::Result {
    guard(|| {
        // We only return our own properties, per the loader spec.
        // SAFETY: the caller passes a valid count pointer.
        unsafe { *property_count_output = 1 };
        if property_capacity_input == 0 {
            // Not XR_ERROR_SIZE_INSUFFICIENT for 0, per the spec.
            return xr::Result::SUCCESS;
        }
        // SAFETY: capacity >= 1, so the caller passes at least one element.
        let props = unsafe { &mut *properties };
        if props.ty != xr::StructureType::API_LAYER_PROPERTIES {
            return xr::Result::ERROR_VALIDATION_FAILURE;
        }
        props.layer_name.fill(0);
        copy_str(&mut props.layer_name, LAYER_NAME);
        props.spec_version = XR_CURRENT_API_VERSION;
        props.layer_version = LAYER_IMPL_VERSION;
        // Quirk kept from C++: the description is copied without clearing the
        // rest of the buffer first.
        copy_str(&mut props.description, LAYER_DESCRIPTION);
        xr::Result::SUCCESS
    })
}

#[allow(unsafe_code)]
pub(crate) unsafe extern "system" fn xr_enumerate_instance_extension_properties(
    layer_name: *const c_char,
    property_capacity_input: u32,
    property_count_output: *mut u32,
    properties: *mut xr::ExtensionProperties,
) -> xr::Result {
    guard(|| {
        // SAFETY: a non-null `layer_name` is NUL-terminated.
        let is_ours = !layer_name.is_null()
            && unsafe { CStr::from_ptr(layer_name) }.to_bytes() == LAYER_NAME.as_bytes();
        if is_ours {
            // We don't implement any instance extensions.
            // SAFETY: the caller passes a valid count pointer.
            unsafe { *property_count_output = 0 };
            return xr::Result::SUCCESS;
        }
        let next_fn = STATE
            .lock()
            .unwrap()
            .as_ref()
            .and_then(|s| s.next.enumerate_instance_extension_properties);
        if let Some(f) = next_fn {
            // SAFETY: the caller's arguments, passed through.
            return unsafe {
                f(
                    layer_name,
                    property_capacity_input,
                    property_count_output,
                    properties,
                )
            };
        }
        if !layer_name.is_null() {
            // Not ours, so it should be an earlier layer, or we'd have a next.
            return xr::Result::ERROR_API_LAYER_NOT_PRESENT;
        }
        // For a null layer name we append our (empty) list to the next's.
        // SAFETY: the caller passes a valid count pointer.
        unsafe { *property_count_output = 0 };
        xr::Result::SUCCESS
    })
}

#[allow(unsafe_code)]
pub(crate) unsafe extern "system" fn xr_get_instance_proc_addr(
    instance: xr::Instance,
    name: *const c_char,
    function: *mut Option<pfn::VoidFunction>,
) -> xr::Result {
    guard(|| {
        // SAFETY: the caller passes a NUL-terminated name.
        let name_str = unsafe { CStr::from_ptr(name) };
        let hooked = match name_str.to_bytes() {
            b"xrCreateSession" => void_fn!(xr_create_session, pfn::CreateSession),
            b"xrDestroySession" => void_fn!(xr_destroy_session, pfn::DestroySession),
            b"xrDestroyInstance" => void_fn!(xr_destroy_instance, pfn::DestroyInstance),
            b"xrEndFrame" => void_fn!(xr_end_frame, pfn::EndFrame),
            // C++ `HOOK_EXT_FUNC`: unsupported, not forwarded, without the extension.
            b"xrCreateVulkanDeviceKHR" | b"xrCreateVulkanInstanceKHR"
                if !HAVE_VULKAN_ENABLE2.load(Ordering::Relaxed) =>
            {
                return xr::Result::ERROR_FUNCTION_UNSUPPORTED;
            }
            b"xrCreateVulkanDeviceKHR" => {
                void_fn!(xr_create_vulkan_device_khr, pfn::CreateVulkanDeviceKHR)
            }
            b"xrCreateVulkanInstanceKHR" => {
                void_fn!(xr_create_vulkan_instance_khr, pfn::CreateVulkanInstanceKHR)
            }
            b"xrEnumerateApiLayerProperties" => {
                void_fn!(
                    xr_enumerate_api_layer_properties,
                    pfn::EnumerateApiLayerProperties
                )
            }
            b"xrEnumerateInstanceExtensionProperties" => void_fn!(
                xr_enumerate_instance_extension_properties,
                pfn::EnumerateInstanceExtensionProperties
            ),
            _ => None,
        };
        if hooked.is_some() {
            // SAFETY: the caller passes a valid out-pointer.
            unsafe { *function = hooked };
            return xr::Result::SUCCESS;
        }
        let next_gipa = STATE
            .lock()
            .unwrap()
            .as_ref()
            .map(|s| s.next.get_instance_proc_addr);
        if let Some(gipa) = next_gipa {
            // SAFETY: the caller's arguments, passed through.
            return unsafe { gipa(instance, name, function) };
        }
        log(&format!(
            "Unsupported OpenXR call '{}' with instance {:#018x} and no next",
            name_str.to_string_lossy(),
            instance.into_raw()
        ));
        xr::Result::ERROR_FUNCTION_UNSUPPORTED
    })
}

#[allow(unsafe_code)]
pub(crate) unsafe extern "system" fn xr_create_api_layer_instance(
    info: *const xr::InstanceCreateInfo,
    layer_info: *const xr::ApiLayerCreateInfo,
    instance: *mut xr::Instance,
) -> xr::Result {
    guard(|| {
        // SAFETY: the loader passes valid structs, and `next_info` points at
        // this layer's entry in the chain.
        let (info_ref, layer_info, our_next) =
            unsafe { (&*info, &*layer_info, &*(*layer_info).next_info) };
        let app = &info_ref.application_info;
        log(&format!(
            "xrCreateApiLayerInstance - Application `{}` (v{}), engine `{}` (v{})",
            bounded(&app.application_name),
            app.application_version,
            bounded(&app.engine_name),
            app.engine_version
        ));
        let mut next_layer_info = *layer_info;
        next_layer_info.next_info = our_next.next;
        let create = our_next
            .next_create_api_layer_instance
            .expect("nextCreateApiLayerInstance");
        // SAFETY: the caller's arguments, with our chain entry stripped.
        let ret = unsafe { create(info, &next_layer_info, instance) };
        if failed(ret) {
            log(&format!("Next xrCreateApiLayerInstance failed: {ret:?}"));
            return ret;
        }

        HAVE_VULKAN_ENABLE2.store(false, Ordering::Relaxed);
        for i in 0..info_ref.enabled_extension_count as usize {
            // SAFETY: the caller passes `enabled_extension_count` valid names.
            let ext = unsafe { CStr::from_ptr(*info_ref.enabled_extension_names.add(i)) };
            let ext = ext.to_string_lossy();
            log(&format!("Application enabled extension: {ext}"));
            if ext == "XR_KHR_composition_layer_depth" {
                log("Application enabled XR_KHR_COMPOSITION_LAYER_DEPTH; runtime bugs are likely");
            }
            if ext == "XR_KHR_vulkan_enable2" {
                HAVE_VULKAN_ENABLE2.store(true, Ordering::Relaxed);
            }
        }

        let gipa = our_next
            .next_get_instance_proc_addr
            .expect("nextGetInstanceProcAddr");
        // SAFETY: the next layer's `xrGetInstanceProcAddr` and the instance it
        // just created.
        let next = unsafe { Next::load(*instance, gipa) };
        let mut state = STATE.lock().unwrap();
        // Like C++, a new instance replaces `Next()` but keeps the runtime and
        // kneeboard globals.
        match state.as_mut() {
            Some(s) => s.next = next,
            None => {
                *state = Some(LayerState {
                    next,
                    runtime_name: String::new(),
                    kneeboard: None,
                })
            }
        }
        log("Created API layer instance");
        xr::Result::SUCCESS
    })
}

/// The layer's only export, found by the loader through the layer JSON.
///
/// # Safety
/// Called by the OpenXR loader: `layer_name` is NUL-terminated and
/// `api_layer_request` is valid.
#[allow(non_snake_case, unsafe_code)]
#[unsafe(no_mangle)]
pub unsafe extern "system" fn OpenKneeboard_xrNegotiateLoaderApiLayerInterface(
    _loader_info: *const xr::NegotiateLoaderInfo,
    layer_name: *const c_char,
    api_layer_request: *mut xr::NegotiateApiLayerRequest,
) -> xr::Result {
    guard(|| {
        log("OpenKneeboard_xrNegotiateLoaderApiLayerInterface");
        // SAFETY: the loader passes a NUL-terminated name.
        let name = unsafe { CStr::from_ptr(layer_name) };
        if name.to_bytes() != LAYER_NAME.as_bytes() {
            log(&format!(
                "Layer name mismatch:\n -{LAYER_NAME}\n +{}",
                name.to_string_lossy()
            ));
            return xr::Result::ERROR_INITIALIZATION_FAILED;
        }
        // SAFETY: the loader passes a valid request struct.
        let request = unsafe { &mut *api_layer_request };
        request.layer_interface_version = XR_CURRENT_LOADER_API_LAYER_VERSION;
        request.layer_api_version = XR_CURRENT_API_VERSION;
        request.get_instance_proc_addr = Some(xr_get_instance_proc_addr);
        request.create_api_layer_instance = Some(xr_create_api_layer_instance);
        xr::Result::SUCCESS
    })
}

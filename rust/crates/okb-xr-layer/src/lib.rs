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
mod fault;
mod fence_log;
mod graphics;
pub mod identity;
mod isolation;
mod kneeboard;
mod next;
mod sprite_batch_layout;
mod swapchain;
#[cfg(test)]
mod test_support;
#[cfg(test)]
mod tests;
mod vulkan;

use std::any::Any;
use std::cell::Cell;
use std::ffi::{CStr, c_char, c_void};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::ptr;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Mutex, MutexGuard, OnceLock, PoisonError};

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
    /// Fresh for each instance, so VR re-entry (a new instance, then a new
    /// Vulkan instance) is hooked like the first entry.
    pub(crate) vulkan: VulkanGlobals,
    /// C++ `gHaveXR_KHR_vulkan_enable2`: the app enabled `XR_KHR_vulkan_enable2`
    /// on this instance.
    pub(crate) have_vulkan_enable2: bool,
}

pub(crate) static STATE: Mutex<Option<LayerState>> = Mutex::new(None);

/// C++ `VulkanXRStates`.
#[derive(Clone, Copy, PartialEq, Debug)]
pub(crate) enum VulkanXrState {
    NoVkEnable2,
    VkEnable2Instance,
    VkEnable2InstanceAndDevice,
}

/// C++ `VulkanXRState()`, `gPFN_vkGetInstanceProcAddr` and `gVKAllocator`,
/// held per instance in [`LayerState::vulkan`].
pub(crate) struct VulkanGlobals {
    pub(crate) state: VulkanXrState,
    pub(crate) get_instance_proc_addr: Option<vk::PFN_vkGetInstanceProcAddr>,
    pub(crate) allocator: *const vk::AllocationCallbacks<'static>,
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

/// A Vulkan hook called out of sequence (C++ `StateMachine::Transition`'s
/// `fatal`): the state is `state`, the hook expects `from`.
pub(crate) struct UnexpectedState {
    state: VulkanXrState,
    from: VulkanXrState,
}

impl std::fmt::Display for UnexpectedState {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(
            f,
            "unexpected state {:?}; expected {:?}",
            self.state, self.from
        )
    }
}

/// Set by a panic or an unexpected state; the hooks then forward every call
/// unmodified until the next `xrCreateApiLayerInstance`.
///
/// Process-wide, not per instance as the Phase 2b spec wants: [`STATE`]'s
/// `next` and kneeboard are process-wide too. The Vulkan state is per instance
/// ([`LayerState::vulkan`]), and this flag is cleared by the next instance
/// creation, so both start over on VR re-entry.
pub(crate) static DISABLED: AtomicBool = AtomicBool::new(false);

#[allow(unsafe_code)]
fn log(message: &str) {
    #[cfg(test)]
    test_support::LOGGED.with_borrow_mut(|l| l.push(message.to_owned()));
    let wide: Vec<u16> = format!("OpenKneeboard-OpenXR-Rust: {message}\n")
        .encode_utf16()
        .chain([0])
        .collect();
    // SAFETY: NUL-terminated UTF-16 string that outlives the call.
    unsafe { OutputDebugStringW(wide.as_ptr()) };
}

/// Disables the layer until the next `xrCreateApiLayerInstance`, logging
/// `reason` once.
fn disable(reason: &str) {
    if !DISABLED.swap(true, Ordering::Relaxed) {
        log(&format!("disabled: {reason}"));
    }
}

/// Locks `m`, recovering it if a caught panic poisoned it (that panic already
/// disabled the layer).
fn lock<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(PoisonError::into_inner)
}

/// The next layer's result for the game's call, set by a body right after it
/// makes that call, so a later panic does not forward the call again.
type Forwarded<R> = Cell<Option<R>>;

fn panic_reason(payload: &(dyn Any + Send)) -> &str {
    payload
        .downcast_ref::<&str>()
        .copied()
        .or_else(|| payload.downcast_ref::<String>().map(String::as_str))
        .unwrap_or("panic")
}

/// Runs an entry point's `body`, or only `forward` (the game's call, passed
/// on unmodified) while the layer is disabled. A panic never unwinds into the
/// loader: it disables the layer and returns the next layer's result, from
/// `Forwarded` if the body already made the call, else from `forward`.
fn guard<R: Copy>(forward: impl FnOnce() -> R, body: impl FnOnce(&Forwarded<R>) -> R) -> R {
    if DISABLED.load(Ordering::Relaxed) {
        return forward();
    }
    catch(forward, body)
}

/// [`guard`] without the disabled check, for the loader-facing functions that
/// describe the layer itself and must work before an instance clears the flag.
fn catch<R: Copy>(fallback: impl FnOnce() -> R, body: impl FnOnce(&Forwarded<R>) -> R) -> R {
    let forwarded = Cell::new(None);
    match catch_unwind(AssertUnwindSafe(|| body(&forwarded))) {
        Ok(ret) => ret,
        Err(payload) => {
            disable(panic_reason(&*payload));
            forwarded.get().unwrap_or_else(fallback)
        }
    }
}

/// Calls the next layer's `f` through `call`; without it, disables the layer
/// and returns `ERROR_FUNCTION_UNSUPPORTED`.
fn call_next<F>(f: Option<F>, name: &str, call: impl FnOnce(F) -> xr::Result) -> xr::Result {
    match f {
        Some(f) => call(f),
        None => {
            disable(&format!("the next layer has no {name}"));
            xr::Result::ERROR_FUNCTION_UNSUPPORTED
        }
    }
}

/// Forwards the game's call to the next layer's function that `pick` selects,
/// unmodified; never panics.
fn forward_to<F>(
    name: &str,
    pick: impl FnOnce(&Next) -> Option<F>,
    call: impl FnOnce(F) -> xr::Result,
) -> xr::Result {
    let f = lock(&STATE).as_ref().and_then(|s| pick(&s.next));
    call_next(f, name, call)
}

/// C++ `Next()`; called before `xrCreateApiLayerInstance` C++ dereferences
/// null, so this panics (and so disables the layer).
fn next() -> Next {
    lock(&STATE)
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
    let forward = move || {
        forward_to(
            "xrCreateSession",
            |n| n.create_session,
            |f| {
                // SAFETY: the caller's arguments, passed through.
                unsafe { f(instance, create_info, session) }
            },
        )
    };
    guard(forward, |forwarded| {
        fault::maybe_panic("xrCreateSession");
        let next = next();
        let Some(get_instance_properties) = next.get_instance_properties else {
            disable("the next layer has no xrGetInstanceProperties");
            return forward();
        };
        let mut props = xr::InstanceProperties {
            ty: xr::StructureType::INSTANCE_PROPERTIES,
            next: ptr::null_mut(),
            runtime_version: xr::Version::new(0, 0, 0),
            runtime_name: [0; xr::MAX_RUNTIME_NAME_SIZE],
        };
        // SAFETY: valid out-struct. The result is ignored, as in C++.
        unsafe { get_instance_properties(instance, &mut props) };
        let runtime_name = bounded(&props.runtime_name);
        log(&format!(
            "In xrCreateSession with OpenXR runtime: '{runtime_name}' v{}",
            props.runtime_version
        ));
        lock(&STATE).as_mut().expect("no instance").runtime_name = runtime_name.clone();

        let ret = call_next(next.create_session, "xrCreateSession", |f| {
            // SAFETY: the caller's arguments, passed through.
            unsafe { f(instance, create_info, session) }
        });
        forwarded.set(Some(ret));
        if failed(ret) {
            log(&format!("next xrCreateSession failed: {ret:?}"));
            return ret;
        }
        log("Next xrCreateSession succeeded");

        let has_kneeboard = lock(&STATE)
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
    let (state, mut get_instance_proc_addr, allocator) = {
        let state = lock(&STATE);
        let vulkan = &state.as_ref().expect("no instance").vulkan;
        (
            vulkan.state,
            vulkan.get_instance_proc_addr,
            vulkan.allocator,
        )
    };
    match state {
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
    if get_instance_proc_addr.is_none() {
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
            get_instance_proc_addr = f.map(|f| unsafe {
                std::mem::transmute::<
                    unsafe extern "system" fn() -> isize,
                    vk::PFN_vkGetInstanceProcAddr,
                >(f)
            });
        }
        if get_instance_proc_addr.is_some() {
            if let Some(s) = lock(&STATE).as_mut() {
                s.vulkan.get_instance_proc_addr = get_instance_proc_addr;
            }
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
    if allocator.is_null() {
        log("Launching Vulkan without a specified allocator");
    }
    let get_instance_proc_addr = get_instance_proc_addr.expect("checked above");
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
    lock(&STATE).as_mut().expect("no instance").kneeboard = Some(kneeboard);
}

/// Takes the kneeboard out of [`STATE`]; dropping it (which calls the next
/// layer) happens after the lock is released.
fn take_kneeboard() -> (Next, Option<SessionKneeboard>) {
    let mut state = lock(&STATE);
    let state = state
        .as_mut()
        .expect("OpenXR call before xrCreateApiLayerInstance");
    (state.next, state.kneeboard.take())
}

/// Moves the instance's [`LayerState::vulkan`] from `from` to `to` and records
/// a non-null `pfnGetInstanceProcAddr` and `vulkanAllocator`; in another state
/// (where C++ terminates) changes nothing and returns `Err`.
#[allow(unsafe_code)]
fn record_vulkan(
    get_instance_proc_addr: Option<xr::platform::VkGetInstanceProcAddr>,
    allocator: *const c_void,
    from: VulkanXrState,
    to: VulkanXrState,
) -> Result<(), UnexpectedState> {
    let mut state = lock(&STATE);
    let vulkan = &mut state.as_mut().expect("no instance").vulkan;
    if vulkan.state != from {
        return Err(UnexpectedState {
            state: vulkan.state,
            from,
        });
    }
    vulkan.state = to;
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
    Ok(())
}

/// `Err` unless the instance's Vulkan state is `from`.
fn expect_vulkan_state(from: VulkanXrState) -> Result<(), UnexpectedState> {
    let state = lock(&STATE).as_ref().expect("no instance").vulkan.state;
    if state == from {
        Ok(())
    } else {
        Err(UnexpectedState { state, from })
    }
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

/// Body of [`xr_create_vulkan_instance_khr`], callable without `guard`;
/// sets `forwarded` once the next layer has the call.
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
    forwarded: &Forwarded<xr::Result>,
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
    // C++ records and transitions even when the call fails, so the transition
    // can come first. Another Vulkan instance on this XR instance (G5: outside
    // the contract) is forwarded unmodified without disabling the layer: the
    // first one's state is kept, so it stays hooked.
    if let Err(e) = record_vulkan(
        orig.pfn_get_instance_proc_addr,
        orig.vulkan_allocator,
        VulkanXrState::NoVkEnable2,
        VulkanXrState::VkEnable2Instance,
    ) {
        log(&format!(
            "another Vulkan instance, forwarded unmodified: {e}"
        ));
        let ret = call_next(
            next().create_vulkan_instance_khr,
            "xrCreateVulkanInstanceKHR",
            // SAFETY: the caller's arguments, passed through.
            |f| unsafe { f(instance, create_info, vulkan_instance, vulkan_result) },
        );
        forwarded.set(Some(ret));
        return ret;
    }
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

    let ret = call_next(
        next().create_vulkan_instance_khr,
        "xrCreateVulkanInstanceKHR",
        // SAFETY: the caller's arguments, with `info` pointing at `vk_info`,
        // which with the names it points at outlives the call.
        |f| unsafe { f(instance, &info, vulkan_instance, vulkan_result) },
    );
    forwarded.set(Some(ret));
    ret
}

/// Body of [`xr_create_vulkan_device_khr`], callable without `guard`;
/// sets `forwarded` once the next layer has the call.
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
    forwarded: &Forwarded<xr::Result>,
) -> xr::Result {
    use create_info::FeaturePatch;

    log("xrCreateVulkanDeviceKHR()");
    if let Err(e) = expect_vulkan_state(VulkanXrState::VkEnable2Instance) {
        disable(&format!("xrCreateVulkanDeviceKHR out of sequence: {e}"));
        let ret = call_next(
            next().create_vulkan_device_khr,
            "xrCreateVulkanDeviceKHR",
            // SAFETY: the caller's arguments, passed through.
            |f| unsafe { f(instance, create_info, vulkan_device, vulkan_result) },
        );
        forwarded.set(Some(ret));
        return ret;
    }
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
    let ret = call_next(
        next().create_vulkan_device_khr,
        "xrCreateVulkanDeviceKHR",
        // SAFETY: the caller's arguments, with `info` pointing at `vk_info`,
        // which with the names and feature structs it points at outlives the call.
        |f| unsafe { f(instance, &info, vulkan_device, vulkan_result) },
    );
    forwarded.set(Some(ret));
    if failed(ret) {
        return ret;
    }
    // Only a concurrent device creation can fail here.
    if let Err(e) = record_vulkan(
        info.pfn_get_instance_proc_addr,
        info.vulkan_allocator,
        VulkanXrState::VkEnable2Instance,
        VulkanXrState::VkEnable2InstanceAndDevice,
    ) {
        disable(&format!("xrCreateVulkanDeviceKHR out of sequence: {e}"));
    }
    ret
}

#[allow(unsafe_code)]
pub(crate) unsafe extern "system" fn xr_create_vulkan_instance_khr(
    instance: xr::Instance,
    create_info: *const xr::VulkanInstanceCreateInfoKHR,
    vulkan_instance: *mut xr::platform::VkInstance,
    vulkan_result: *mut xr::platform::VkResult,
) -> xr::Result {
    let forward = move || {
        forward_to(
            "xrCreateVulkanInstanceKHR",
            |n| n.create_vulkan_instance_khr,
            // SAFETY: the caller's arguments, passed through.
            |f| unsafe { f(instance, create_info, vulkan_instance, vulkan_result) },
        )
    };
    guard(forward, |forwarded| {
        fault::maybe_panic("xrCreateVulkanInstanceKHR");
        // SAFETY: the caller's arguments, passed through.
        unsafe {
            create_vulkan_instance(
                instance,
                create_info,
                vulkan_instance,
                vulkan_result,
                forwarded,
            )
        }
    })
}

#[allow(unsafe_code)]
pub(crate) unsafe extern "system" fn xr_create_vulkan_device_khr(
    instance: xr::Instance,
    create_info: *const xr::VulkanDeviceCreateInfoKHR,
    vulkan_device: *mut xr::platform::VkDevice,
    vulkan_result: *mut xr::platform::VkResult,
) -> xr::Result {
    let forward = move || {
        forward_to(
            "xrCreateVulkanDeviceKHR",
            |n| n.create_vulkan_device_khr,
            // SAFETY: the caller's arguments, passed through.
            |f| unsafe { f(instance, create_info, vulkan_device, vulkan_result) },
        )
    };
    guard(forward, |forwarded| {
        fault::maybe_panic("xrCreateVulkanDeviceKHR");
        // SAFETY: the caller's arguments, passed through.
        unsafe {
            create_vulkan_device(
                instance,
                create_info,
                vulkan_device,
                vulkan_result,
                forwarded,
            )
        }
    })
}

#[allow(unsafe_code)]
pub(crate) unsafe extern "system" fn xr_destroy_session(session: xr::Session) -> xr::Result {
    // SAFETY: the caller's handle, passed through.
    let call = move |f: pfn::DestroySession| unsafe { f(session) };
    guard(
        || forward_to("xrDestroySession", |n| n.destroy_session, call),
        |_| {
            fault::maybe_panic("xrDestroySession");
            // C++ deletes the kneeboard before forwarding.
            let (next, kneeboard) = take_kneeboard();
            drop(kneeboard);
            call_next(next.destroy_session, "xrDestroySession", call)
        },
    )
}

#[allow(unsafe_code)]
pub(crate) unsafe extern "system" fn xr_destroy_instance(instance: xr::Instance) -> xr::Result {
    // SAFETY: the caller's handle, passed through.
    let call = move |f: pfn::DestroyInstance| unsafe { f(instance) };
    guard(
        || forward_to("xrDestroyInstance", |n| n.destroy_instance, call),
        |_| {
            fault::maybe_panic("xrDestroyInstance");
            // C++ deletes the kneeboard before forwarding.
            let (next, kneeboard) = take_kneeboard();
            drop(kneeboard);
            call_next(next.destroy_instance, "xrDestroyInstance", call)
        },
    )
}

#[allow(unsafe_code)]
pub(crate) unsafe extern "system" fn xr_end_frame(
    session: xr::Session,
    frame_end_info: *const xr::FrameEndInfo,
) -> xr::Result {
    // SAFETY: the caller's arguments, passed through. Every path forwards the
    // game's own `frame_end_info`, never a frame info the layer built.
    let call = move |f: pfn::EndFrame| unsafe { f(session, frame_end_info) };
    let forward = move || forward_to("xrEndFrame", |n| n.end_frame, call);
    guard(forward, |forwarded| {
        fault::maybe_panic("xrEndFrame");
        let (next, kneeboard) = take_kneeboard();
        let Some(mut kneeboard) = kneeboard else {
            return call_next(next.end_frame, "xrEndFrame", call);
        };
        let ret = match catch_unwind(AssertUnwindSafe(|| {
            kneeboard.end_frame(session, frame_end_info)
        })) {
            Ok(ret) => ret,
            Err(payload) => {
                // Its GPU objects are in an unknown state: leak them rather
                // than run their teardown.
                std::mem::forget(kneeboard);
                disable(panic_reason(&*payload));
                return forward();
            }
        };
        forwarded.set(Some(ret));
        // ponytail: assumes no destroy/create re-enters during xrEndFrame (C++'s
        // single frame thread); a re-entrant destroy would be undone here.
        lock(&STATE).as_mut().expect("no instance").kneeboard = Some(kneeboard);
        ret
    })
}

#[allow(unsafe_code)]
pub(crate) unsafe extern "system" fn xr_enumerate_api_layer_properties(
    property_capacity_input: u32,
    property_count_output: *mut u32,
    properties: *mut xr::ApiLayerProperties,
) -> xr::Result {
    // Describes the layer itself, so it answers while disabled too.
    catch(
        || xr::Result::ERROR_RUNTIME_FAILURE,
        |_| {
            fault::maybe_panic("xrEnumerateApiLayerProperties");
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
        },
    )
}

#[allow(unsafe_code)]
pub(crate) unsafe extern "system" fn xr_enumerate_instance_extension_properties(
    layer_name: *const c_char,
    property_capacity_input: u32,
    property_count_output: *mut u32,
    properties: *mut xr::ExtensionProperties,
) -> xr::Result {
    // Describes the layer itself, so it answers while disabled too.
    catch(
        || xr::Result::ERROR_RUNTIME_FAILURE,
        |_| {
            fault::maybe_panic("xrEnumerateInstanceExtensionProperties");
            // SAFETY: a non-null `layer_name` is NUL-terminated.
            let is_ours = !layer_name.is_null()
                && unsafe { CStr::from_ptr(layer_name) }.to_bytes() == LAYER_NAME.as_bytes();
            if is_ours {
                // We don't implement any instance extensions.
                // SAFETY: the caller passes a valid count pointer.
                unsafe { *property_count_output = 0 };
                return xr::Result::SUCCESS;
            }
            let next_fn = lock(&STATE)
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
        },
    )
}

#[allow(unsafe_code)]
pub(crate) unsafe extern "system" fn xr_get_instance_proc_addr(
    instance: xr::Instance,
    name: *const c_char,
    function: *mut Option<pfn::VoidFunction>,
) -> xr::Result {
    // SAFETY: the caller's arguments, passed through.
    let call = move |f: pfn::GetInstanceProcAddr| unsafe { f(instance, name, function) };
    let forward = || {
        forward_to(
            "xrGetInstanceProcAddr",
            |n| Some(n.get_instance_proc_addr),
            call,
        )
    };
    guard(forward, |_| {
        fault::maybe_panic("xrGetInstanceProcAddr");
        // SAFETY: the caller passes a NUL-terminated name.
        let name_str = unsafe { CStr::from_ptr(name) };
        let hooked = match name_str.to_bytes() {
            b"xrCreateSession" => void_fn!(xr_create_session, pfn::CreateSession),
            b"xrDestroySession" => void_fn!(xr_destroy_session, pfn::DestroySession),
            b"xrDestroyInstance" => void_fn!(xr_destroy_instance, pfn::DestroyInstance),
            b"xrEndFrame" => void_fn!(xr_end_frame, pfn::EndFrame),
            // C++ `HOOK_EXT_FUNC`: unsupported, not forwarded, without the extension.
            b"xrCreateVulkanDeviceKHR" | b"xrCreateVulkanInstanceKHR"
                if !lock(&STATE).as_ref().is_some_and(|s| s.have_vulkan_enable2) =>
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
        let next_gipa = lock(&STATE).as_ref().map(|s| s.next.get_instance_proc_addr);
        if let Some(gipa) = next_gipa {
            return call(gipa);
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
    // A new instance starts enabled. A disabled instance's kneeboard is in an
    // unknown state: leak it rather than drop it or let it block this one.
    if DISABLED.swap(false, Ordering::Relaxed) {
        std::mem::forget(lock(&STATE).as_mut().and_then(|s| s.kneeboard.take()));
    }
    // SAFETY: the loader passes a valid `layer_info` whose `next_info` points
    // at this layer's entry in the chain.
    let our_next = unsafe { &*(*layer_info).next_info };
    // SAFETY: as above.
    let mut next_layer_info = unsafe { *layer_info };
    next_layer_info.next_info = our_next.next;
    let create = move || {
        call_next(
            our_next.next_create_api_layer_instance,
            "nextCreateApiLayerInstance",
            // SAFETY: the caller's arguments, with our chain entry stripped.
            |f| unsafe { f(info, &next_layer_info, instance) },
        )
    };
    guard(create, |forwarded| {
        fault::maybe_panic("xrCreateApiLayerInstance");
        // SAFETY: the loader passes a valid create info.
        let info_ref = unsafe { &*info };
        let app = &info_ref.application_info;
        log(&format!(
            "xrCreateApiLayerInstance - Application `{}` (v{}), engine `{}` (v{})",
            bounded(&app.application_name),
            app.application_version,
            bounded(&app.engine_name),
            app.engine_version
        ));
        let ret = create();
        forwarded.set(Some(ret));
        if failed(ret) {
            log(&format!("Next xrCreateApiLayerInstance failed: {ret:?}"));
            return ret;
        }

        let Some(gipa) = our_next.next_get_instance_proc_addr else {
            disable("the next layer has no xrGetInstanceProcAddr");
            return ret;
        };
        // SAFETY: the next layer's `xrGetInstanceProcAddr` and the instance it
        // just created.
        let next = unsafe { Next::load(*instance, gipa) };
        let mut have_vulkan_enable2 = false;
        for i in 0..info_ref.enabled_extension_count as usize {
            // SAFETY: the caller passes `enabled_extension_count` valid names.
            let ext = unsafe { CStr::from_ptr(*info_ref.enabled_extension_names.add(i)) };
            let ext = ext.to_string_lossy();
            log(&format!("Application enabled extension: {ext}"));
            if ext == "XR_KHR_composition_layer_depth" {
                log("Application enabled XR_KHR_COMPOSITION_LAYER_DEPTH; runtime bugs are likely");
            }
            if ext == "XR_KHR_vulkan_enable2" {
                have_vulkan_enable2 = true;
            }
        }
        {
            let mut state = lock(&STATE);
            // Like C++, a new instance keeps the runtime and kneeboard globals;
            // `Next()` and the Vulkan state are the new instance's.
            let s = state.get_or_insert_with(|| LayerState {
                next,
                runtime_name: String::new(),
                kneeboard: None,
                vulkan: VulkanGlobals::new(),
                have_vulkan_enable2,
            });
            s.next = next;
            s.vulkan = VulkanGlobals::new();
            s.have_vulkan_enable2 = have_vulkan_enable2;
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
    // Not gated: negotiation precedes the instance that clears `DISABLED`.
    catch(
        || xr::Result::ERROR_INITIALIZATION_FAILED,
        |_| {
            fault::maybe_panic("xrNegotiateLoaderApiLayerInterface");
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
        },
    )
}

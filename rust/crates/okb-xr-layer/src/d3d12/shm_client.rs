//! C++ `SHM::D3D12::Reader` (`src/lib/SHM/D3D12.cpp`).
#![allow(unsafe_code)]

use std::cell::Cell;
use std::rc::Rc;

use crate::fence_log::FenceLog;
use okb_shm::v2::Reader;
use okb_shm::wire::{Config, PixelSize};
use okb_shm::{ConsumerKind, Frame, SWAPCHAIN_LENGTH};
use windows::Win32::Foundation::HANDLE;
use windows::Win32::Graphics::Direct3D12::{
    D3D12_FENCE_FLAG_NONE, ID3D12CommandQueue, ID3D12Device, ID3D12Fence, ID3D12Resource,
};
use windows::Win32::System::Threading::{CreateEventW, INFINITE, WaitForSingleObject};
use windows::core::{Owned, PCWSTR};

/// C++ `SHM::D3D12::Frame`; `layers` stay in the [`Frame`].
pub struct MappedFrame<'a> {
    pub config: &'a Config,
    pub texture: &'a ID3D12Resource,
    pub texture_size: PixelSize,
}

/// C++ `FrameD3D12Resources`.
#[derive(Default)]
struct CachedResources {
    texture_handle: u64,
    texture: Option<(ID3D12Resource, PixelSize)>,
    fence_handle: u64,
    fence: Option<ID3D12Fence>,
}

pub struct ShmClient {
    reader: Reader<Box<dyn FnMut()>>,
    /// Set by the reader's session callback; [`ShmClient::map`] then drops the
    /// cache (C++ `OnSessionChanged`: `DropResources()`).
    pub(super) session_changed: Rc<Cell<bool>>,
    device: ID3D12Device,
    queue: ID3D12CommandQueue,
    frames: [CachedResources; SWAPCHAIN_LENGTH],
    pub(super) fence_log: FenceLog,
}

/// Blocks until `queue` has finished its submitted work (C++ `DropResources`'s wait).
///
/// # Panics
/// On HRESULT failure.
pub(super) fn wait_for_queue(device: &ID3D12Device, queue: &ID3D12CommandQueue) {
    // SAFETY: live device, queue and fence; `event` is a valid auto-reset event
    // that outlives the wait.
    unsafe {
        let fence: ID3D12Fence = device
            .CreateFence(0, D3D12_FENCE_FLAG_NONE)
            .expect("CreateFence");
        queue.Signal(&fence, 1).expect("Signal");
        let event = Owned::new(CreateEventW(None, false, false, PCWSTR::null()).expect("event"));
        fence
            .SetEventOnCompletion(1, *event)
            .expect("SetEventOnCompletion");
        // C++ ignores the wait result.
        WaitForSingleObject(*event, INFINITE);
    }
}

impl ShmClient {
    /// `None` where the SHM reader can't be opened.
    pub fn new(device: &ID3D12Device, queue: &ID3D12CommandQueue) -> Option<Self> {
        // SAFETY: plain COM call on a live device.
        let luid = unsafe { device.GetAdapterLuid() };
        let session_changed = Rc::new(Cell::new(false));
        let flag = session_changed.clone();
        let reader = Reader::new(
            &crate::identity::shm_names(),
            ConsumerKind::OpenXrD3d12,
            (u64::from(luid.HighPart as u32) << 32) | u64::from(luid.LowPart),
            Box::new(move || flag.set(true)) as Box<dyn FnMut()>,
        )?;
        Some(Self {
            reader,
            session_changed,
            device: device.clone(),
            queue: queue.clone(),
            frames: Default::default(),
            fence_log: FenceLog::default(),
        })
    }

    pub fn reader(&mut self) -> &mut Reader<Box<dyn FnMut()>> {
        &mut self.reader
    }

    /// C++ `SHM::D3D12::Reader::Map`.
    ///
    /// # Panics
    /// On HRESULT failure, or an `index` past the swapchain (C++ `.at()`).
    pub fn map<'a>(&'a mut self, frame: &'a Frame) -> MappedFrame<'a> {
        // A no-op when the caller already called it after `maybe_get`.
        self.drop_if_session_changed();
        let com = &mut self.frames[usize::from(frame.index)];
        if com.texture_handle != frame.texture {
            com.texture_handle = frame.texture;
            com.texture = None;
        }

        let device = &self.device;
        let texture_handle = handle(com.texture_handle);
        let (texture, texture_size) = com.texture.get_or_insert_with(|| {
            let mut texture: Option<ID3D12Resource> = None;
            // SAFETY: the reader owns the handle until the next session change,
            // which also clears this cache before it is used again; valid out-pointer.
            unsafe { device.OpenSharedHandle(texture_handle, &mut texture) }
                .expect("OpenSharedHandle(texture)");
            let texture = texture.expect("OpenSharedHandle returned null");
            // SAFETY: plain COM call on a live resource.
            let desc = unsafe { texture.GetDesc() };
            let size = PixelSize {
                width: desc.Width as u32,
                height: desc.Height,
            };
            (texture, size)
        });
        MappedFrame {
            config: &frame.config,
            texture,
            texture_size: *texture_size,
        }
    }

    /// Opens and caches the frame's fence and polls it; never waits. `false`
    /// if the fence can't be opened or `fence_in` is negative.
    pub fn fence_ready(&mut self, frame: &Frame) -> bool {
        self.drop_if_session_changed();
        let com = &mut self.frames[usize::from(frame.index)];
        if com.fence_handle != frame.fence {
            com.fence_handle = frame.fence;
            com.fence = None;
        }
        if com.fence.is_none() {
            let mut fence: Option<ID3D12Fence> = None;
            // SAFETY: the reader owns the handle until the next session change,
            // which also clears this cache; valid out-pointer.
            let opened = unsafe {
                self.device
                    .OpenSharedHandle(handle(frame.fence), &mut fence)
            };
            match opened {
                Ok(()) => com.fence = fence,
                Err(e) => self
                    .fence_log
                    .once("D3D12", frame, "OpenSharedHandle failed", e),
            }
        }
        let Some(fence) = &com.fence else {
            return false;
        };
        // SAFETY: plain COM call on a live fence.
        u64::try_from(frame.fence_in).is_ok_and(|v| unsafe { fence.GetCompletedValue() } >= v)
    }

    /// `true` only if the texture and fence cached for `frame.index` are still
    /// the ones `frame` names, so it can be drawn again.
    pub fn can_redraw(&self, frame: &Frame) -> bool {
        let com = &self.frames[usize::from(frame.index)];
        com.texture.is_some()
            && com.texture_handle == frame.texture
            && com.fence.is_some()
            && com.fence_handle == frame.fence
    }

    /// C++ `OnSessionChanged`: `DropResources` if the reader saw a new SHM
    /// session. Call it right after `maybe_get`, as C++ runs it inside
    /// `MaybeGet`: it waits for the game's queue to idle, which must happen
    /// before a runtime swapchain image is acquired, not while one is held.
    pub fn drop_if_session_changed(&mut self) {
        if self.session_changed.replace(false) {
            self.drop_resources();
        }
    }

    /// C++ `DropResources`.
    fn drop_resources(&mut self) {
        wait_for_queue(&self.device, &self.queue);
        self.frames = Default::default();
    }
}

impl Drop for ShmClient {
    fn drop(&mut self) {
        // A panic while unwinding aborts the process: skip the work that can
        // panic, leaking or freeing early rather than taking the game down.
        if std::thread::panicking() {
            return;
        }
        self.drop_resources();
    }
}

fn handle(raw: u64) -> HANDLE {
    HANDLE(raw as usize as *mut _)
}

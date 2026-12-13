//! C++ `SHM::D3D11::Reader` (`src/lib/SHM/D3D11.cpp`).
#![allow(unsafe_code)]

use std::cell::Cell;
use std::rc::Rc;

use crate::fence_log::FenceLog;
use okb_shm::v2::Reader;
use okb_shm::wire::Config;
use okb_shm::{ConsumerKind, Frame, SWAPCHAIN_LENGTH};
use windows::Win32::Foundation::HANDLE;
use windows::Win32::Graphics::Direct3D11::{
    ID3D11Device, ID3D11Device5, ID3D11Fence, ID3D11ShaderResourceView, ID3D11Texture2D,
};
use windows::Win32::Graphics::Dxgi::IDXGIDevice;
use windows::core::Interface;

/// C++ `SHM::D3D11::Frame`; `layers` stay in the [`Frame`].
pub struct MappedFrame<'a> {
    pub config: &'a Config,
    pub srv: &'a ID3D11ShaderResourceView,
}

/// C++ `FrameD3D11Resources`.
#[derive(Default)]
struct CachedResources {
    texture_handle: u64,
    texture: Option<ID3D11Texture2D>,
    srv: Option<ID3D11ShaderResourceView>,
    fence_handle: u64,
    fence: Option<ID3D11Fence>,
}

pub struct ShmClient {
    reader: Reader<Box<dyn FnMut()>>,
    /// Set by the reader's session callback; [`ShmClient::map`] then drops the
    /// cache (C++ `OnSessionChanged`: `mFrames = {}`).
    pub(super) session_changed: Rc<Cell<bool>>,
    device: ID3D11Device5,
    frames: [CachedResources; SWAPCHAIN_LENGTH],
    pub(super) fence_log: FenceLog,
}

/// The adapter LUID, bit-cast to `u64` as C++ `GetLUID` does.
///
/// # Panics
/// On HRESULT failure (C++ `check_hresult`).
fn luid(device: &ID3D11Device) -> u64 {
    let dxgi: IDXGIDevice = device.cast().expect("IDXGIDevice");
    // SAFETY: plain COM calls on live interfaces.
    let desc = unsafe { dxgi.GetAdapter().and_then(|a| a.GetDesc()) }.expect("adapter desc");
    let luid = desc.AdapterLuid;
    (u64::from(luid.HighPart as u32) << 32) | u64::from(luid.LowPart)
}

impl ShmClient {
    /// `None` where the SHM reader can't be opened.
    ///
    /// # Panics
    /// If the device lacks `ID3D11Device5` or the LUID query fails (C++ throws).
    pub fn new(device: &ID3D11Device) -> Option<Self> {
        let session_changed = Rc::new(Cell::new(false));
        let flag = session_changed.clone();
        let reader = Reader::new(
            &crate::identity::shm_names(),
            ConsumerKind::OpenXrD3d11,
            luid(device),
            Box::new(move || flag.set(true)) as Box<dyn FnMut()>,
        )?;
        Some(Self {
            reader,
            session_changed,
            device: device.cast().expect("ID3D11Device5"),
            frames: Default::default(),
            fence_log: FenceLog::default(),
        })
    }

    pub fn reader(&mut self) -> &mut Reader<Box<dyn FnMut()>> {
        &mut self.reader
    }

    /// C++ `OnSessionChanged` (`mFrames = {}`) if the reader saw a new SHM
    /// session. Call it right after `maybe_get`, as C++ runs it inside `MaybeGet`.
    pub fn drop_if_session_changed(&mut self) {
        if self.session_changed.replace(false) {
            self.frames = Default::default();
        }
    }

    /// C++ `SHM::D3D11::Reader::Map`.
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
            com.srv = None;
        }

        let device = &self.device;
        let texture_handle = handle(com.texture_handle);
        let texture = com.texture.get_or_insert_with(|| {
            // SAFETY: the reader owns the handle until the next session change,
            // which also clears this cache before it is used again.
            unsafe { device.OpenSharedResource1(texture_handle) }.expect("OpenSharedResource1")
        });
        let srv = com.srv.get_or_insert_with(|| {
            let mut srv = None;
            // SAFETY: valid texture and out-pointer.
            unsafe { device.CreateShaderResourceView(&*texture, None, Some(&mut srv)) }
                .expect("CreateShaderResourceView");
            srv.expect("CreateShaderResourceView returned null")
        });
        MappedFrame {
            config: &frame.config,
            srv,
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
            let mut fence = None;
            // SAFETY: the reader owns the handle until the next session change,
            // which also clears this cache; valid out-pointer.
            let opened = unsafe { self.device.OpenSharedFence(handle(frame.fence), &mut fence) };
            match opened {
                Ok(()) => com.fence = fence,
                Err(e) => self
                    .fence_log
                    .once("D3D11", frame, "OpenSharedFence failed", e),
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
}

fn handle(raw: u64) -> HANDLE {
    HANDLE(raw as usize as *mut _)
}

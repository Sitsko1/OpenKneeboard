//! The graphics-API boundary of the session kneeboard: what C++
//! `OpenXRKneeboard` needs from `OpenXRD3D11Kneeboard` / `OpenXRD3D12Kneeboard`.
#![forbid(unsafe_code)]

use okb_shm::wire::PixelSize;
use openxr_sys as xr;

use crate::Next;
use crate::compose::LayerSprite;

pub(crate) trait Graphics {
    /// C++ `GetSHM()`; `None` where the reader could not be opened.
    fn shm_reader(&mut self) -> Option<&mut okb_shm::v2::Reader<Box<dyn FnMut()>>>;
    /// C++ `OnSessionChanged`, which runs inside `MaybeGet`: drops cached SHM
    /// resources if the reader saw a new session. Called right after every
    /// `maybe_get`, so any GPU wait it does happens before a swapchain image is
    /// acquired.
    fn on_shm_read(&mut self);
    /// C++ `CreateSwapchain`; `None` is C++ `nullptr`. Keeps the per-image resources.
    fn create_swapchain(
        &mut self,
        next: &Next,
        session: xr::Session,
        size: PixelSize,
    ) -> Option<xr::Swapchain>;
    /// C++ `ReleaseSwapchainResources` for the current swapchain.
    fn release_swapchain_resources(&mut self);
    /// What [`crate::kneeboard::Kneeboard`]'s `Drop` calls: the derived C++
    /// destructor's swapchain cleanup. D3D's releases the resources; Vulkan's
    /// only waits on its fences, so it must not terminate when none are active.
    fn release_on_drop(&mut self) {
        self.release_swapchain_resources();
    }
    /// Opens and caches the frame's per-index fence and polls it; never waits.
    /// `true` once the feeder's GPU work for `frame` has completed.
    fn frame_ready(&mut self, frame: &okb_shm::Frame) -> bool;
    /// `true` only if the cached texture and fence for `frame.index` still have
    /// `frame.texture` and `frame.fence` as their handles, so `frame` can be
    /// drawn again.
    fn can_redraw(&self, frame: &okb_shm::Frame) -> bool;
    /// C++ `RenderLayers` with `RenderMode::ClearAndRender`.
    fn render_layers(
        &mut self,
        image_index: u32,
        size: PixelSize,
        frame: &okb_shm::Frame,
        sprites: &[LayerSprite],
    );
}

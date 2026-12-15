//! The session kneeboard's frame logic: C++ `OpenXRKneeboard` (`xrEndFrame` and
//! its helpers), generic over the graphics API.
#![allow(unsafe_code)]

use std::ptr;
use std::sync::Mutex;

use crate::compose::{atlas_key, atlas_sizes, compose, is_upscaling_enabled};
use crate::graphics::Graphics;
use crate::isolation::{Budget, FRAME_BUDGET_NS, OVER_BUDGET_FRAMES, heartbeat_stale};
use crate::{Next, failed, log};
use okb_shm::wire::PixelSize;
use okb_shm::{ReadError, active_consumers};
use okb_vr::{ActiveViewUpdate, Pose, Quat, SpriteAtlas, Vec3, VrKneeboard};
use openxr_sys as xr;

const POSE_IDENTITY: xr::Posef = xr::Posef {
    orientation: xr::Quaternionf {
        x: 0.0,
        y: 0.0,
        z: 0.0,
        w: 1.0,
    },
    position: xr::Vector3f {
        x: 0.0,
        y: 0.0,
        z: 0.0,
    },
};

/// C++ `Pose {}`.
const POSE_DEFAULT: Pose = Pose {
    position: Vec3::new(0.0, 0.0, 0.0),
    orientation: Quat {
        x: 0.0,
        y: 0.0,
        z: 0.0,
        w: 1.0,
    },
};

/// The C++ `GetHMDPose` function statics: process-wide, keyed by display time,
/// starting at 0.
static HMD_POSE_CACHE: Mutex<(i64, Pose)> = Mutex::new((0, POSE_DEFAULT));

/// C++ `check_xrresult`: `fatal()` on failure.
fn check(result: xr::Result, what: &str) {
    if let Err(reason) = checked(result, what) {
        panic!("{reason}");
    }
}

/// [`check`] without the panic, for the frame path (R5).
fn checked(result: xr::Result, what: &str) -> Result<(), String> {
    if failed(result) {
        Err(format!("OpenXR call failed: {what}: {result:?}"))
    } else {
        Ok(())
    }
}

/// C++ `GetXrPosef`.
fn xr_pose(pose: &Pose) -> xr::Posef {
    let (p, o) = (pose.position, pose.orientation);
    xr::Posef {
        orientation: xr::Quaternionf {
            x: o.x,
            y: o.y,
            z: o.z,
            w: o.w,
        },
        position: xr::Vector3f {
            x: p.x,
            y: p.y,
            z: p.z,
        },
    }
}

pub(crate) struct Kneeboard<G: Graphics> {
    next: Next,
    max_layer_count: u32,
    local_space: xr::Space,
    view_space: xr::Space,
    runtime_name: String,

    swapchain: xr::Swapchain,
    swapchain_size: PixelSize,

    atlas_key: u64,
    atlas: Option<SpriteAtlas>,

    vr: VrKneeboard,
    names: okb_shm::Names,

    graphics: G,

    /// The newest frame that finished on the GPU, drawn again while a later one
    /// is still pending.
    last_good: Option<okb_shm::Frame>,

    /// The quads appended to the game's layers, and the forwarded layer list;
    /// kept until the next call, as in C++.
    quads: Vec<xr::CompositionLayerQuad>,
    layers: Vec<*const xr::CompositionLayerBaseHeader>,

    /// The clock the heartbeat watchdog reads; tests replace it.
    pub(crate) now_ns: fn() -> i64,
    /// The heartbeat is stale and the kneeboard is hidden (R3).
    stale: bool,
    /// The layer's own per-frame time against its budget (R4).
    budget: Budget,
}

impl<G: Graphics> Kneeboard<G> {
    /// C++ `OpenXRKneeboard` constructor, then `make_graphics` runs as the
    /// derived-class constructor does.
    ///
    /// # Panics
    /// If a runtime call fails (C++ `fatal`), or `make_graphics` panics.
    pub(crate) fn new(
        next: &Next,
        instance: xr::Instance,
        system: xr::SystemId,
        session: xr::Session,
        runtime_name: &str,
        make_graphics: impl FnOnce() -> G,
    ) -> Self {
        log("OpenXRKneeboard::OpenXRKneeboard");
        // SAFETY: all-zero is a valid `XrSystemProperties` (null `next`, zero
        // ids and counts, empty name).
        let mut props: xr::SystemProperties = unsafe { std::mem::zeroed() };
        props.ty = xr::StructureType::SYSTEM_PROPERTIES;
        // SAFETY: valid out-struct.
        check(
            unsafe {
                next.get_system_properties.expect("xrGetSystemProperties")(
                    instance, system, &mut props,
                )
            },
            "xrGetSystemProperties",
        );
        let system_graphics = props.graphics_properties;
        log(&format!(
            "XR system: {}",
            crate::bounded(&props.system_name)
        ));
        log(&format!(
            "System supports up to {} layers, with a suggested resolution of {}x{}",
            system_graphics.max_layer_count,
            system_graphics.max_swapchain_image_width,
            system_graphics.max_swapchain_image_height
        ));

        let create_space = |ty| {
            let info = xr::ReferenceSpaceCreateInfo {
                ty: xr::StructureType::REFERENCE_SPACE_CREATE_INFO,
                next: ptr::null(),
                reference_space_type: ty,
                pose_in_reference_space: POSE_IDENTITY,
            };
            let mut space = xr::Space::NULL;
            // SAFETY: valid create info and out-pointer.
            check(
                unsafe {
                    next.create_reference_space.expect("xrCreateReferenceSpace")(
                        session, &info, &mut space,
                    )
                },
                "xrCreateReferenceSpace",
            );
            space
        };
        let local_space = create_space(xr::ReferenceSpaceType::LOCAL);
        let view_space = create_space(xr::ReferenceSpaceType::VIEW);

        if runtime_name.starts_with("Varjo") {
            log("Varjo runtime detected");
        }

        let graphics = make_graphics();

        Self {
            next: *next,
            max_layer_count: system_graphics.max_layer_count,
            local_space,
            view_space,
            runtime_name: runtime_name.to_owned(),
            swapchain: xr::Swapchain::NULL,
            swapchain_size: PixelSize::default(),
            atlas_key: 0,
            atlas: None,
            vr: VrKneeboard::new(),
            names: crate::identity::shm_names(),
            graphics,
            last_good: None,
            quads: Vec::new(),
            layers: Vec::new(),
            now_ns: okb_shm::steady_clock_now_ns,
            stale: false,
            budget: Budget::default(),
        }
    }

    /// The layer's work has run over its frame budget for a sustained run of
    /// frames (R4). Nothing acts on it yet.
    #[cfg_attr(not(test), expect(dead_code, reason = "read by Phase 4"))]
    pub(crate) fn over_budget(&self) -> bool {
        self.budget.over_budget()
    }

    /// C++ `OpenXRKneeboard::xrEndFrame`. Where C++ terminates on a failed
    /// swapchain or OpenXR call, or an atlas index past its atlas, this
    /// disables the layer and forwards the game's call unmodified (R5).
    ///
    /// # Panics
    /// Where C++ terminates and R5 does not cover it: an SHM handle
    /// duplication failure, an atlas that does not fit.
    pub(crate) fn end_frame(
        &mut self,
        session: xr::Session,
        frame_end_info: *const xr::FrameEndInfo,
    ) -> xr::Result {
        crate::fault::maybe_panic("Kneeboard::end_frame");
        let start = (self.now_ns)();
        let next_end_frame = self.next.end_frame.expect("xrEndFrame");
        // SAFETY: the caller's arguments, passed through.
        let forward = || unsafe { next_end_frame(session, frame_end_info) };
        // Unknown runtime state: from here on, forward everything unmodified.
        let disable_and_forward = |reason: &str| {
            crate::disable(reason);
            forward()
        };
        // SAFETY: the game passes a valid `XrFrameEndInfo`.
        let info = unsafe { *frame_end_info };
        if info.layer_count == 0 {
            return forward();
        }

        // C++ `if (!shm)`: no reader, or no feeder.
        let Some(reader) = self.graphics.shm_reader() else {
            return forward();
        };
        if !reader.has_feeder() {
            self.last_good = None;
            return forward();
        }
        // R3: the app stopped updating its heartbeat, so show nothing until it
        // resumes. Not a fault: the layer stays enabled.
        if heartbeat_stale(reader.heartbeat_ns(), (self.now_ns)()) {
            if !self.stale {
                log("heartbeat stale: hiding the kneeboard");
            }
            self.stale = true;
            self.last_good = None;
            return forward();
        }
        if self.stale {
            log("heartbeat resumed");
            self.stale = false;
        }
        let read = reader.maybe_get();
        // C++ runs `OnSessionChanged` inside `MaybeGet`, whatever it returns, and
        // so before the swapchain image is acquired.
        self.graphics.on_shm_read();
        let frame = match read {
            Ok(frame) => frame,
            Err(ReadError::Frame(_)) => return forward(),
            // C++ throws from `MaybeGet`, inside a `noexcept` hook.
            Err(ReadError::DuplicateHandle(e)) => panic!("DuplicateHandle failed: {e}"),
        };
        if frame.layers.is_empty() {
            return forward();
        }
        // Never wait on the GPU: a pending frame draws the last completed one.
        let frame = if self.graphics.frame_ready(&frame) {
            self.last_good = Some(frame.clone());
            frame
        } else {
            match self.last_good.take() {
                Some(good) if self.graphics.can_redraw(&good) => {
                    self.last_good = Some(good.clone());
                    good
                }
                _ => return forward(),
            }
        };

        // C++ `GetSpriteAtlas`.
        let upscale = is_upscaling_enabled(&frame.config, &self.runtime_name);
        let key = atlas_key(&frame.config, upscale);
        if self.atlas_key != key {
            self.atlas_key = key;
            self.atlas = Some(
                SpriteAtlas::new(&atlas_sizes(&frame.layers, upscale))
                    .expect("Can not fit SpriteAtlas in resource limits"),
            );
        }
        let swapchain_size = self.atlas.as_ref().expect("no sprite atlas").size();

        if self.swapchain != xr::Swapchain::NULL && self.swapchain_size != swapchain_size {
            self.graphics.release_swapchain_resources();
            // SAFETY: our swapchain; the result is ignored, as in C++.
            unsafe { self.next.destroy_swapchain.expect("xrDestroySwapchain")(self.swapchain) };
            self.swapchain = xr::Swapchain::NULL;
        }
        if self.swapchain == xr::Swapchain::NULL {
            let Some(swapchain) =
                self.graphics
                    .create_swapchain(&self.next, session, swapchain_size)
            else {
                return disable_and_forward("Failed to create swapchain");
            };
            self.swapchain = swapchain;
            self.swapchain_size = swapchain_size;
            log(&format!(
                "Created {}x{} swapchain",
                swapchain_size.width, swapchain_size.height
            ));
        }
        // The graphics found unknown state (Vulkan: releasing an inactive
        // swapchain) and disabled the layer.
        if crate::DISABLED.load(std::sync::atomic::Ordering::Relaxed) {
            return forward();
        }

        let hmd = self.hmd_pose(info.display_time);
        let (vr_layers, update) = self.vr.get_layers(&frame.config, &frame.layers, hmd);
        // C++ `GetLayers` calls `SetActiveInGameViewID` itself.
        if let ActiveViewUpdate::Set(id) = update {
            active_consumers::set_active_in_game_view_id(&self.names, id);
        }
        let atlas = self.atlas.as_ref().expect("no sprite atlas");
        let (quads, sprites) = match compose(
            &frame.config,
            &vr_layers,
            atlas,
            self.max_layer_count,
            info.layer_count,
        ) {
            Ok(Some(composed)) => composed,
            Ok(None) => return forward(),
            Err(e) => {
                return disable_and_forward(&format!(
                    "atlas index {} past its atlas: a layer was added without a texture size change",
                    e.index
                ));
            }
        };

        // SAFETY: the game passes `layer_count` valid layer pointers.
        let game_layers =
            unsafe { std::slice::from_raw_parts(info.layers, info.layer_count as usize) };
        self.quads.clear();
        self.quads
            .extend(quads.iter().map(|q| xr::CompositionLayerQuad {
                ty: xr::StructureType::COMPOSITION_LAYER_QUAD,
                next: ptr::null(),
                // The shared texture is premultiplied.
                layer_flags: xr::CompositionLayerFlags::BLEND_TEXTURE_SOURCE_ALPHA,
                space: self.local_space,
                eye_visibility: xr::EyeVisibility::BOTH,
                sub_image: xr::SwapchainSubImage {
                    swapchain: self.swapchain,
                    image_rect: xr::Rect2Di {
                        offset: xr::Offset2Di {
                            x: q.image_rect.offset.x as i32,
                            y: q.image_rect.offset.y as i32,
                        },
                        extent: xr::Extent2Di {
                            width: q.image_rect.size.width as i32,
                            height: q.image_rect.size.height as i32,
                        },
                    },
                    image_array_index: 0,
                },
                pose: xr_pose(&q.pose),
                size: xr::Extent2Df {
                    width: q.size.x,
                    height: q.size.y,
                },
            }));
        self.layers.clear();
        self.layers.extend_from_slice(game_layers);
        self.layers
            .extend(self.quads.iter().map(|q| ptr::from_ref(q).cast()));

        let mut index = u32::MAX;
        // SAFETY: our swapchain and a valid out-pointer.
        let result = unsafe {
            self.next
                .acquire_swapchain_image
                .expect("xrAcquireSwapchainImage")(
                self.swapchain, ptr::null(), &mut index
            )
        };
        if let Err(reason) = checked(result, "xrAcquireSwapchainImage") {
            return disable_and_forward(&reason);
        }
        let wait_info = xr::SwapchainImageWaitInfo {
            ty: xr::StructureType::SWAPCHAIN_IMAGE_WAIT_INFO,
            next: ptr::null(),
            timeout: xr::Duration::INFINITE,
        };
        // SAFETY: our swapchain and a valid wait info.
        let result = unsafe {
            self.next
                .wait_swapchain_image
                .expect("xrWaitSwapchainImage")(self.swapchain, &wait_info)
        };
        if let Err(reason) = checked(result, "xrWaitSwapchainImage") {
            return disable_and_forward(&reason);
        }

        self.graphics
            .render_layers(index, self.swapchain_size, &frame, &sprites);

        // SAFETY: our swapchain.
        let result = unsafe {
            self.next
                .release_swapchain_image
                .expect("xrReleaseSwapchainImage")(self.swapchain, ptr::null())
        };
        if let Err(reason) = checked(result, "xrReleaseSwapchainImage") {
            return disable_and_forward(&reason);
        }

        let mut next_info = info;
        next_info.layers = self.layers.as_ptr();
        next_info.layer_count = self.layers.len() as u32;
        // Must stay the last fallible step: after a caught panic the R2 guard forwards the
        // game's original frame info, so a panic past this call would forward the frame twice.
        // The layer's own time ends here; the runtime's xrEndFrame is not ours.
        let layer_ns = (self.now_ns)() - start;
        if self.budget.record(layer_ns) {
            log(&format!(
                "over frame budget: {OVER_BUDGET_FRAMES} frames over {FRAME_BUDGET_NS} ns, last {layer_ns} ns"
            ));
        }
        // SAFETY: `next_info` and the layers it points at live until the call returns.
        let result = unsafe { next_end_frame(session, &next_info) };
        if failed(result) {
            log(&format!("Next xrEndFrame failed: {result:?}"));
        }
        result
    }

    /// C++ `GetHMDPose`.
    fn hmd_pose(&self, display_time: xr::Time) -> Pose {
        let mut cache = crate::lock(&HMD_POSE_CACHE);
        if display_time.as_nanos() == cache.0 {
            return cache.1;
        }
        // SAFETY: all-zero is a valid `XrSpaceLocation`.
        let mut location: xr::SpaceLocation = unsafe { std::mem::zeroed() };
        location.ty = xr::StructureType::SPACE_LOCATION;
        // SAFETY: our spaces and a valid out-struct.
        let result = unsafe {
            self.next.locate_space.expect("xrLocateSpace")(
                self.view_space,
                self.local_space,
                display_time,
                &mut location,
            )
        };
        if result != xr::Result::SUCCESS {
            return POSE_DEFAULT;
        }
        let desired =
            xr::SpaceLocationFlags::ORIENTATION_VALID | xr::SpaceLocationFlags::POSITION_VALID;
        if !location.location_flags.contains(desired) {
            return POSE_DEFAULT;
        }
        let (p, o) = (location.pose.position, location.pose.orientation);
        *cache = (
            display_time.as_nanos(),
            Pose {
                position: Vec3::new(p.x, p.y, p.z),
                orientation: Quat {
                    x: o.x,
                    y: o.y,
                    z: o.z,
                    w: o.w,
                },
            },
        );
        cache.1
    }
}
impl<G: Graphics> Drop for Kneeboard<G> {
    /// C++ `~OpenXRD3D11Kneeboard` releases the swapchain resources (derived
    /// members; `~OpenXRVulkanKneeboard` waits on its fences) before
    /// `~OpenXRKneeboard` destroys the spaces and swapchain.
    fn drop(&mut self) {
        // A panic while unwinding aborts the process: skip the work that can
        // panic, leaking or freeing early rather than taking the game down.
        if std::thread::panicking() {
            return;
        }
        self.graphics.release_on_drop();
        // SAFETY: our handles; results are ignored, as in C++.
        unsafe {
            if self.local_space != xr::Space::NULL {
                self.next.destroy_space.expect("xrDestroySpace")(self.local_space);
            }
            if self.view_space != xr::Space::NULL {
                self.next.destroy_space.expect("xrDestroySpace")(self.view_space);
            }
            if self.swapchain != xr::Swapchain::NULL {
                self.next.destroy_swapchain.expect("xrDestroySwapchain")(self.swapchain);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use okb_shm::v2::{Reader, Writer};
    use okb_shm::wire::{CBool, Config, LayerConfig, PixelRect, VrLayer};
    use okb_shm::{ConsumerKind, Names, Version};
    use windows::Win32::System::Threading::CreateEventW;

    use super::*;
    use crate::compose::LayerSprite;
    use crate::isolation::STALE_AFTER_NS;
    use crate::test_support::{
        CALLS, FAKE_INSTANCE, RUNTIME_END_FRAME_NS, TEST_NOW_NS, fake_get_instance_proc_addr,
        logged_containing, record, setup, test_now,
    };

    const LUID: u64 = 1;

    /// Records the frame logic's calls into [`CALLS`]; owns a real SHM reader.
    struct Recording {
        reader: Reader<Box<dyn FnMut()>>,
        ready: bool,
        /// Makes `create_swapchain` return `None`.
        swapchain_fails: bool,
        redrawable: bool,
        /// The `fence_in` of every frame drawn, to tell which frame it was.
        drawn: Vec<i64>,
        /// How long `render_layers` takes on [`TEST_NOW_NS`].
        render_ns: i64,
    }

    impl Graphics for Recording {
        fn shm_reader(&mut self) -> Option<&mut Reader<Box<dyn FnMut()>>> {
            Some(&mut self.reader)
        }
        fn on_shm_read(&mut self) {
            record("on_shm_read");
        }
        fn create_swapchain(
            &mut self,
            _: &Next,
            _: xr::Session,
            _: PixelSize,
        ) -> Option<xr::Swapchain> {
            record("create_swapchain");
            (!self.swapchain_fails).then(|| xr::Swapchain::from_raw(0x5c))
        }
        fn release_swapchain_resources(&mut self) {
            record("release_swapchain_resources");
        }
        fn release_on_drop(&mut self) {
            record("release_on_drop");
        }
        fn render_layers(
            &mut self,
            _: u32,
            _: PixelSize,
            frame: &okb_shm::Frame,
            _: &[LayerSprite],
        ) {
            record("render_layers");
            self.drawn.push(frame.fence_in);
            TEST_NOW_NS.set(TEST_NOW_NS.get() + self.render_ns);
        }
        fn frame_ready(&mut self, _: &okb_shm::Frame) -> bool {
            self.ready
        }
        fn can_redraw(&self, _: &okb_shm::Frame) -> bool {
            self.redrawable
        }
    }

    /// A feeder on test-only SHM names, in this process.
    struct Feeder {
        writer: Writer,
        texture: u64,
        fence: u64,
    }

    impl Feeder {
        /// Publishes one VR layer of `side` x `side` pixels.
        fn submit(&mut self, side: u32) {
            self.submit_layers(side, 1);
        }

        /// Publishes `count` VR layers of `side` x `side` pixels, on a texture
        /// of that size.
        fn submit_layers(&mut self, side: u32, count: u64) {
            let size = PixelSize {
                width: side,
                height: side,
            };
            let mut config = Config {
                texture_size: size,
                ..Config::default()
            };
            // Keeps the kneeboard off the real active-consumers SHM.
            config.vr.enable_gaze_input_focus = CBool::FALSE;
            let layers: Vec<_> = (1..=count)
                .map(|layer_id| LayerConfig {
                    layer_id,
                    vr_enabled: true.into(),
                    vr: VrLayer {
                        location_on_texture: PixelRect {
                            size,
                            ..PixelRect::default()
                        },
                        ..VrLayer::default()
                    },
                    ..LayerConfig::default()
                })
                .collect();
            let info = self.writer.begin_frame();
            self.writer
                .submit_frame(&info, &config, &layers, self.texture, self.fence);
        }
    }

    fn event() -> u64 {
        // SAFETY: default security, auto-reset, unnamed. Leaked: the reader
        // duplicates it from this process for the whole test.
        unsafe { CreateEventW(None, false, false, None) }
            .expect("CreateEventW")
            .0 as usize as u64
    }

    fn test_names(test: &str) -> Names {
        Names::new(
            &format!("okb-test.xr-layer.{test}.{}", std::process::id()),
            Version {
                major: 1,
                minor: 0,
                patch: 0,
                build: 0,
            },
        )
    }

    fn feeder(names: &Names) -> Feeder {
        Feeder {
            writer: Writer::new(names, LUID).expect("SHM writer"),
            texture: event(),
            fence: event(),
        }
    }

    fn kneeboard(test: &str) -> (Kneeboard<Recording>, Feeder) {
        let names = test_names(test);
        let feeder = feeder(&names);
        let reader = Reader::new(
            &names,
            ConsumerKind::OpenXrVulkan2,
            LUID,
            Box::new(|| record("session_changed")) as Box<dyn FnMut()>,
        )
        .expect("SHM reader");
        // SAFETY: the fake next layer's entry point, for its fake instance.
        let next = unsafe {
            Next::load(
                xr::Instance::from_raw(FAKE_INSTANCE),
                fake_get_instance_proc_addr,
            )
        };
        let kneeboard = Kneeboard::new(
            &next,
            xr::Instance::from_raw(FAKE_INSTANCE),
            xr::SystemId::from_raw(1),
            xr::Session::from_raw(1),
            "FakeRuntime",
            || Recording {
                reader,
                ready: true,
                swapchain_fails: false,
                redrawable: true,
                drawn: Vec::new(),
                render_ns: 0,
            },
        );
        let mut kneeboard = kneeboard;
        kneeboard.now_ns = test_now;
        (kneeboard, feeder)
    }

    /// Sets the test clock to `age_ns` past the reader's current heartbeat.
    fn set_heartbeat_age(kneeboard: &mut Kneeboard<Recording>, age_ns: i64) {
        TEST_NOW_NS.set(kneeboard.graphics.reader.heartbeat_ns() + age_ns);
    }

    /// `true` if the game's own frame info was forwarded (unmodified).
    fn end_frame(kneeboard: &mut Kneeboard<Recording>) -> bool {
        // The fake only forwards the pointer, never dereferences it.
        let game_layer: *const xr::CompositionLayerBaseHeader = ptr::without_provenance(0x10);
        let info = xr::FrameEndInfo {
            ty: xr::StructureType::FRAME_END_INFO,
            next: ptr::null(),
            display_time: xr::Time::from_nanos(1),
            environment_blend_mode: xr::EnvironmentBlendMode::OPAQUE,
            layer_count: 1,
            layers: &game_layer,
        };
        let ret = kneeboard.end_frame(xr::Session::from_raw(1), &info);
        assert_eq!(ret, xr::Result::SUCCESS);
        CALLS.with_borrow(|c| c.end_frame.last().expect("no xrEndFrame").0 == ptr::from_ref(&info))
    }

    fn disabled() -> bool {
        crate::DISABLED.load(std::sync::atomic::Ordering::Relaxed)
    }

    /// The atlas cache key is the texture size only: a frame that adds a layer
    /// without changing it indexes past the cached atlas (C++ terminates).
    #[test]
    fn atlas_overrun_forwards_and_disables() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("atlas-overrun");
        feeder.submit(64);
        assert!(!end_frame(&mut kneeboard));
        assert!(!disabled());

        feeder.submit_layers(64, 2);
        assert!(end_frame(&mut kneeboard), "not forwarded unmodified");
        assert!(disabled());
        assert_eq!(kneeboard.graphics.drawn.len(), 1);
    }

    #[test]
    fn failed_swapchain_creation_forwards_and_disables() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("swapchain-fails");
        kneeboard.graphics.swapchain_fails = true;
        feeder.submit(64);
        assert!(end_frame(&mut kneeboard), "not forwarded unmodified");
        assert!(disabled());
        assert!(kneeboard.graphics.drawn.is_empty());
    }

    #[test]
    fn failed_swapchain_acquire_forwards_and_disables() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("acquire-fails");
        CALLS.with_borrow_mut(|c| c.acquire_fail = true);
        feeder.submit(64);
        assert!(end_frame(&mut kneeboard), "not forwarded unmodified");
        assert!(disabled());
        assert!(kneeboard.graphics.drawn.is_empty());
    }

    fn take_order() -> Vec<&'static str> {
        CALLS.with_borrow_mut(|c| std::mem::take(&mut c.order))
    }

    /// The Phase 1c hardware lesson: the SHM session-change drop (a GPU wait)
    /// must run before the runtime's swapchain image is acquired.
    #[test]
    fn on_shm_read_runs_before_swapchain_acquire() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("shm-read-order");
        feeder.submit(64);
        end_frame(&mut kneeboard);
        assert_eq!(
            take_order(),
            [
                "session_changed",
                "on_shm_read",
                "create_swapchain",
                "xrAcquireSwapchainImage",
                "render_layers",
            ]
        );
    }

    /// A frame overwritten while it was read is "no frame this time", like `NoFeeder`:
    /// the game's layers are forwarded alone, and the next read renders again.
    #[test]
    fn torn_frame_forwards_without_rendering() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("torn");
        feeder.submit(64);
        end_frame(&mut kneeboard);
        take_order();

        feeder.writer.tear_latest_for_tests();
        end_frame(&mut kneeboard);
        assert_eq!(take_order(), ["on_shm_read"]);

        feeder.submit(64);
        end_frame(&mut kneeboard);
        assert_eq!(
            take_order(),
            ["on_shm_read", "xrAcquireSwapchainImage", "render_layers"]
        );
    }

    #[test]
    fn atlas_resize_releases_before_create() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("atlas-resize");
        feeder.submit(64);
        end_frame(&mut kneeboard);
        take_order();

        feeder.submit(128);
        end_frame(&mut kneeboard);
        assert_eq!(
            take_order(),
            [
                "on_shm_read",
                "release_swapchain_resources",
                "xrDestroySwapchain",
                "create_swapchain",
                "xrAcquireSwapchainImage",
                "render_layers",
            ]
        );
    }

    #[test]
    fn drop_releases_through_release_on_drop() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("drop-release");
        feeder.submit(64);
        end_frame(&mut kneeboard);
        take_order();

        drop(kneeboard);
        assert_eq!(take_order(), ["release_on_drop", "xrDestroySwapchain"]);
    }

    #[test]
    fn late_frame_draws_last_good() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("late-draws-last-good");
        feeder.submit(64);
        end_frame(&mut kneeboard);
        take_order();

        kneeboard.graphics.ready = false;
        feeder.submit(64);
        end_frame(&mut kneeboard);
        let drawn = &kneeboard.graphics.drawn;
        assert_eq!(drawn.len(), 2);
        assert_eq!(drawn[1], drawn[0]);
    }

    #[test]
    fn pending_first_frame_forwards_unmodified() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("pending-first");
        kneeboard.graphics.ready = false;
        feeder.submit(64);
        end_frame(&mut kneeboard);
        assert_eq!(take_order(), ["session_changed", "on_shm_read"]);
        assert!(kneeboard.graphics.drawn.is_empty());
    }

    #[test]
    fn pending_after_handle_change_draws_nothing() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("pending-handle-change");
        feeder.submit(64);
        end_frame(&mut kneeboard);

        kneeboard.graphics.ready = false;
        kneeboard.graphics.redrawable = false;
        feeder.submit(64);
        end_frame(&mut kneeboard);
        assert_eq!(kneeboard.graphics.drawn.len(), 1);
    }

    #[test]
    fn session_change_clears_redraw() {
        let _g = setup();
        let test = "session-change";
        let (mut kneeboard, feeder0) = kneeboard(test);
        let mut feeder0 = feeder0;
        feeder0.submit(64);
        end_frame(&mut kneeboard);

        // The feeder goes away, then a new one starts a new session.
        drop(feeder0);
        end_frame(&mut kneeboard);
        let mut feeder1 = feeder(&test_names(test));
        kneeboard.graphics.ready = false;
        feeder1.submit(64);
        end_frame(&mut kneeboard);
        assert_eq!(kneeboard.graphics.drawn.len(), 1);
    }

    /// A panic while the HMD pose cache is held poisons it. A later frame must
    /// still render, not panic (and so disable the layer) again.
    #[test]
    fn poisoned_hmd_pose_cache_still_renders() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("poisoned-hmd-pose-cache");
        let _ = std::thread::spawn(|| {
            let _cache = HMD_POSE_CACHE.lock();
            panic!("poisons HMD_POSE_CACHE");
        })
        .join();
        assert!(HMD_POSE_CACHE.is_poisoned());

        feeder.submit(64);
        end_frame(&mut kneeboard);
        assert_eq!(kneeboard.graphics.drawn.len(), 1);
        assert!(!disabled());
    }

    #[test]
    fn ready_frame_replaces_last_good() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("ready-replaces");
        feeder.submit(64);
        end_frame(&mut kneeboard);
        feeder.submit(64);
        end_frame(&mut kneeboard);

        kneeboard.graphics.ready = false;
        feeder.submit(64);
        end_frame(&mut kneeboard);
        let drawn = &kneeboard.graphics.drawn;
        assert_eq!(drawn.len(), 3);
        assert_ne!(drawn[1], drawn[0]);
        assert_eq!(drawn[2], drawn[1]);
    }

    #[test]
    fn fresh_heartbeat_draws() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("hb-fresh");
        feeder.submit(64);
        set_heartbeat_age(&mut kneeboard, 0);
        assert!(!end_frame(&mut kneeboard));
        assert_eq!(kneeboard.graphics.drawn.len(), 1);
    }

    #[test]
    fn stale_heartbeat_forwards() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("hb-stale");
        feeder.submit(64);
        set_heartbeat_age(&mut kneeboard, STALE_AFTER_NS + 1);
        assert!(end_frame(&mut kneeboard));
        assert!(kneeboard.graphics.drawn.is_empty());
        assert!(!disabled());
    }

    #[test]
    fn resumed_heartbeat_draws_again() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("hb-resumed");
        feeder.submit(64);
        set_heartbeat_age(&mut kneeboard, STALE_AFTER_NS + 1);
        assert!(end_frame(&mut kneeboard));
        set_heartbeat_age(&mut kneeboard, 0);
        assert!(!end_frame(&mut kneeboard));
        assert_eq!(kneeboard.graphics.drawn.len(), 1);
    }

    #[test]
    fn stale_clears_last_good() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("hb-clears-last-good");
        feeder.submit(64);
        set_heartbeat_age(&mut kneeboard, 0);
        end_frame(&mut kneeboard);

        set_heartbeat_age(&mut kneeboard, STALE_AFTER_NS + 1);
        assert!(end_frame(&mut kneeboard));

        kneeboard.graphics.ready = false;
        feeder.submit(64);
        set_heartbeat_age(&mut kneeboard, 0);
        assert!(end_frame(&mut kneeboard));
        assert_eq!(kneeboard.graphics.drawn.len(), 1);
    }

    #[test]
    fn stale_episode_logs_once() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("hb-logs-once");
        feeder.submit(64);
        set_heartbeat_age(&mut kneeboard, STALE_AFTER_NS + 1);
        for _ in 0..3 {
            end_frame(&mut kneeboard);
        }
        set_heartbeat_age(&mut kneeboard, 0);
        end_frame(&mut kneeboard);
        assert_eq!(logged_containing("heartbeat stale"), 1);
        assert_eq!(logged_containing("heartbeat resumed"), 1);
    }

    #[test]
    fn detach_while_stale_then_reattach_draws() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("hb-detach");
        feeder.submit(64);
        set_heartbeat_age(&mut kneeboard, STALE_AFTER_NS + 1);
        assert!(end_frame(&mut kneeboard));
        feeder.writer.detach();
        assert!(end_frame(&mut kneeboard));

        feeder.submit(64);
        set_heartbeat_age(&mut kneeboard, 0);
        assert!(!end_frame(&mut kneeboard));
        assert_eq!(kneeboard.graphics.drawn.len(), 1);
        assert_eq!(logged_containing("heartbeat resumed"), 1);
    }

    /// One fresh worked frame.
    fn worked_frame(kneeboard: &mut Kneeboard<Recording>, feeder: &mut Feeder) {
        feeder.submit(64);
        set_heartbeat_age(kneeboard, 0);
        assert!(!end_frame(kneeboard));
    }

    #[test]
    fn slow_frames_set_over_budget() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("budget-slow");
        kneeboard.graphics.render_ns = 1_000_000;
        for _ in 0..9 {
            worked_frame(&mut kneeboard, &mut feeder);
        }
        assert!(!kneeboard.over_budget());
        worked_frame(&mut kneeboard, &mut feeder);
        assert!(kneeboard.over_budget());
        assert_eq!(logged_containing("over frame budget"), 1);
    }

    #[test]
    fn fast_frame_clears_over_budget() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("budget-clears");
        kneeboard.graphics.render_ns = 1_000_000;
        for _ in 0..10 {
            worked_frame(&mut kneeboard, &mut feeder);
        }
        assert!(kneeboard.over_budget());
        kneeboard.graphics.render_ns = 0;
        worked_frame(&mut kneeboard, &mut feeder);
        assert!(!kneeboard.over_budget());
    }

    #[test]
    fn forwarded_time_is_excluded() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("budget-forwarded");
        RUNTIME_END_FRAME_NS.set(10_000_000);
        for _ in 0..20 {
            worked_frame(&mut kneeboard, &mut feeder);
        }
        assert!(!kneeboard.over_budget());
    }

    #[test]
    fn early_forward_frames_do_not_count() {
        let _g = setup();
        let (mut kneeboard, mut feeder) = kneeboard("budget-early");
        kneeboard.graphics.render_ns = 1_000_000;
        for _ in 0..9 {
            worked_frame(&mut kneeboard, &mut feeder);
        }
        for _ in 0..3 {
            feeder.submit(64);
            set_heartbeat_age(&mut kneeboard, STALE_AFTER_NS + 1);
            assert!(end_frame(&mut kneeboard));
        }
        worked_frame(&mut kneeboard, &mut feeder);
        assert!(kneeboard.over_budget());
    }
}

//! The session kneeboard's frame logic: C++ `OpenXRKneeboard` (`xrEndFrame` and
//! its helpers), generic over the graphics API.
#![allow(unsafe_code)]

use std::ptr;
use std::sync::Mutex;

use crate::compose::{atlas_key, atlas_sizes, compose, is_upscaling_enabled};
use crate::graphics::Graphics;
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
    assert!(!failed(result), "OpenXR call failed: {what}: {result:?}");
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

    /// The quads appended to the game's layers, and the forwarded layer list;
    /// kept until the next call, as in C++.
    quads: Vec<xr::CompositionLayerQuad>,
    layers: Vec<*const xr::CompositionLayerBaseHeader>,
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
            quads: Vec::new(),
            layers: Vec::new(),
        }
    }

    /// C++ `OpenXRKneeboard::xrEndFrame`.
    ///
    /// # Panics
    /// Where C++ terminates: a failed swapchain call, an SHM handle
    /// duplication failure, an atlas that does not fit, an out-of-range index.
    pub(crate) fn end_frame(
        &mut self,
        session: xr::Session,
        frame_end_info: *const xr::FrameEndInfo,
    ) -> xr::Result {
        let next_end_frame = self.next.end_frame.expect("xrEndFrame");
        // SAFETY: the caller's arguments, passed through.
        let forward = || unsafe { next_end_frame(session, frame_end_info) };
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
            return forward();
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
            self.swapchain = self
                .graphics
                .create_swapchain(&self.next, session, swapchain_size)
                .expect("Failed to create swapchain");
            self.swapchain_size = swapchain_size;
            log(&format!(
                "Created {}x{} swapchain",
                swapchain_size.width, swapchain_size.height
            ));
        }

        let hmd = self.hmd_pose(info.display_time);
        let (vr_layers, update) = self.vr.get_layers(&frame.config, &frame.layers, hmd);
        // C++ `GetLayers` calls `SetActiveInGameViewID` itself.
        if let ActiveViewUpdate::Set(id) = update {
            active_consumers::set_active_in_game_view_id(&self.names, id);
        }
        let atlas = self.atlas.as_ref().expect("no sprite atlas");
        let Some((quads, sprites)) = compose(
            &frame.config,
            &vr_layers,
            atlas,
            self.max_layer_count,
            info.layer_count,
        ) else {
            return forward();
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
        check(
            unsafe {
                self.next
                    .acquire_swapchain_image
                    .expect("xrAcquireSwapchainImage")(
                    self.swapchain, ptr::null(), &mut index
                )
            },
            "xrAcquireSwapchainImage",
        );
        let wait_info = xr::SwapchainImageWaitInfo {
            ty: xr::StructureType::SWAPCHAIN_IMAGE_WAIT_INFO,
            next: ptr::null(),
            timeout: xr::Duration::INFINITE,
        };
        // SAFETY: our swapchain and a valid wait info.
        check(
            unsafe {
                self.next
                    .wait_swapchain_image
                    .expect("xrWaitSwapchainImage")(self.swapchain, &wait_info)
            },
            "xrWaitSwapchainImage",
        );

        self.graphics
            .render_layers(index, self.swapchain_size, &frame, &sprites);

        // SAFETY: our swapchain.
        check(
            unsafe {
                self.next
                    .release_swapchain_image
                    .expect("xrReleaseSwapchainImage")(self.swapchain, ptr::null())
            },
            "xrReleaseSwapchainImage",
        );

        let mut next_info = info;
        next_info.layers = self.layers.as_ptr();
        next_info.layer_count = self.layers.len() as u32;
        // SAFETY: `next_info` and the layers it points at live until the call returns.
        let result = unsafe { next_end_frame(session, &next_info) };
        if failed(result) {
            log(&format!("Next xrEndFrame failed: {result:?}"));
        }
        result
    }

    /// C++ `GetHMDPose`.
    fn hmd_pose(&self, display_time: xr::Time) -> Pose {
        let mut cache = HMD_POSE_CACHE.lock().unwrap();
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
    /// members) before `~OpenXRKneeboard` destroys the spaces and swapchain.
    fn drop(&mut self) {
        self.graphics.release_swapchain_resources();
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

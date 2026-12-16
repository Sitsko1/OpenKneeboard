//! Round trips through the C ABI, as the C++ SHM library calls it.

use std::cell::Cell;
use std::ffi::CString;
use std::mem::MaybeUninit;
use std::os::windows::io::AsRawHandle;

use super::*;

const LUID: u64 = 7;
const VIEWER: u32 = u32::MAX;

fn names(test: &str) -> *mut ShmNames {
    let domain = CString::new(format!("okb-test.ffi.{test}.{}", std::process::id())).unwrap();
    // SAFETY: `domain` is NUL-terminated.
    let names = unsafe { okb_shm_names_new(domain.as_ptr(), 1, 0, 0, 0) };
    assert!(!names.is_null());
    names
}

/// Any handle the reader can duplicate; the tests never use it as a texture.
fn handle_source() -> std::fs::File {
    std::fs::File::open(std::env::current_exe().unwrap()).unwrap()
}

/// # Safety
/// `w` is a live `OkbShmWriter`.
unsafe fn submit(w: *mut ShmWriter, global_input_layer_id: u64, handle: u64) -> NextFrameInfo {
    let config = Config {
        global_input_layer_id,
        ..Config::default()
    };
    let layers = [10, 11].map(|layer_id| LayerConfig {
        layer_id,
        vr_enabled: true.into(),
        ..LayerConfig::default()
    });
    // SAFETY: `w` is live per the contract; `layers` holds `layers.len()` entries.
    unsafe {
        let info = okb_shm_writer_begin_frame(w);
        okb_shm_writer_submit_frame(
            w,
            info,
            &config,
            layers.as_ptr(),
            layers.len(),
            handle,
            handle,
        );
        info
    }
}

/// # Safety
/// `r` is a live `OkbShmReader`.
unsafe fn get(r: *mut ShmReader) -> (i32, MaybeUninit<Frame>) {
    let mut out = MaybeUninit::uninit();
    // SAFETY: `r` is live per the contract; `out` is valid for writes.
    let code = unsafe { okb_shm_reader_maybe_get(r, out.as_mut_ptr()) };
    (code, out)
}

#[test]
fn ffi_round_trip() {
    let names = names("roundtrip");
    // SAFETY: `names` is live.
    assert!(unsafe { &*names }.0.frames.ends_with("-v2"));
    let file = handle_source();
    let handle = file.as_raw_handle() as usize as u64;
    // SAFETY: every handle is used live, on this thread, and freed once.
    unsafe {
        let w = okb_shm_writer_new(names, LUID);
        let r = okb_shm_reader_new(names, VIEWER, LUID, None, std::ptr::null_mut());
        okb_shm_names_free(names);
        assert!(!w.is_null() && !r.is_null());
        assert!(!okb_shm_reader_has_feeder(r));
        assert_eq!(get(r).0, SHM_READ_NO_FEEDER);

        let info = submit(w, 3, handle);
        assert!(okb_shm_reader_has_feeder(r));
        let (code, out) = get(r);
        assert_eq!(code, SHM_READ_OK);
        let f = out.assume_init();
        assert_eq!(f.config.global_input_layer_id, 3);
        assert_eq!(f.layer_count, 2);
        assert_eq!(f.layers[0].layer_id, 10);
        assert_eq!(f.layers[1].layer_id, 11);
        assert_ne!(f.texture, 0);
        assert_ne!(f.fence, 0);
        assert_eq!(f.fence_in, info.fence_out);
        assert_eq!(f.index, info.texture_index);
        assert_eq!(okb_shm_writer_frame_count(w), 1);
        assert_eq!(okb_shm_reader_frame_count(r), 1);

        okb_shm_writer_submit_empty_frame(w);
        assert_eq!(get(r).0, SHM_READ_NO_LAYERS);
        okb_shm_writer_detach(w);
        assert_eq!(get(r).0, SHM_READ_NO_FEEDER);

        okb_shm_reader_free(r);
        okb_shm_writer_free(w);
    }
}

#[test]
fn ffi_torn_maps_to_code() {
    // Pinned: the C++ side switches on these values.
    assert_eq!(
        [
            SHM_READ_OK,
            SHM_READ_INCORRECT_GPU,
            SHM_READ_NO_FEEDER,
            SHM_READ_NO_LAYERS,
            SHM_READ_UNUSABLE_HANDLES,
            SHM_READ_TORN
        ],
        [0, 1, 2, 3, 4, 5]
    );
    let names = names("torn");
    let file = handle_source();
    let handle = file.as_raw_handle() as usize as u64;
    // SAFETY: every handle is used live, on this thread, and freed once.
    unsafe {
        let w = okb_shm_writer_new(names, LUID);
        let r = okb_shm_reader_new(names, VIEWER, LUID, None, std::ptr::null_mut());
        okb_shm_names_free(names);
        submit(w, 1, handle);
        assert_eq!(get(r).0, SHM_READ_OK);
        (*w).0.tear_latest_for_tests();
        assert_eq!(get(r).0, SHM_READ_TORN);
        okb_shm_reader_free(r);
        okb_shm_writer_free(w);
    }
}

/// # Safety
/// `ctx` points to a live `Cell<u32>`.
unsafe extern "C" fn count_call(ctx: *mut c_void) {
    // SAFETY: per the contract.
    let calls = unsafe { &*ctx.cast::<Cell<u32>>() };
    calls.set(calls.get() + 1);
}

#[test]
fn ffi_session_callback_invoked() {
    let names = names("session");
    let file = handle_source();
    let handle = file.as_raw_handle() as usize as u64;
    let calls = Cell::new(0u32);
    let ctx = std::ptr::from_ref(&calls).cast_mut().cast();
    // SAFETY: every handle is used live, on this thread, and freed once; `calls` outlives the
    // reader.
    unsafe {
        let w = okb_shm_writer_new(names, LUID);
        let r = okb_shm_reader_new(names, VIEWER, LUID, Some(count_call), ctx);
        okb_shm_names_free(names);
        submit(w, 1, handle);
        assert_eq!(get(r).0, SHM_READ_OK);
        assert_eq!(calls.get(), 1);
        submit(w, 2, handle);
        assert_eq!(get(r).0, SHM_READ_OK);
        assert_eq!(calls.get(), 1, "same session");

        // A detach starts a new session with the next frame.
        okb_shm_writer_detach(w);
        submit(w, 3, handle);
        assert_eq!(get(r).0, SHM_READ_OK);
        assert_eq!(calls.get(), 2);
        okb_shm_reader_free(r);
        okb_shm_writer_free(w);
    }
}

#[test]
fn writer_heartbeat_stamps() {
    let names = names("heartbeat");
    let file = handle_source();
    let handle = file.as_raw_handle() as usize as u64;
    // SAFETY: `names` and `w` are live, used on this thread, and freed once.
    unsafe {
        let w = okb_shm_writer_new(names, LUID);
        let reader = v2::Reader::new(&(*names).0, ConsumerKind::OpenXrD3d11, LUID, || {}).unwrap();
        okb_shm_names_free(names);
        submit(w, 3, handle);
        let hb = reader.heartbeat_ns();
        assert_ne!(hb, 0);
        let start = okb_shm::steady_clock_now_ns();
        while okb_shm::steady_clock_now_ns() == start {
            std::hint::spin_loop();
        }
        okb_shm_writer_heartbeat(w);
        assert!(reader.heartbeat_ns() > hb);
        okb_shm_writer_free(w);
    }
}

use std::cell::Cell;
use std::sync::atomic::Ordering;
use std::time::{Duration, Instant};

use super::{NO_SLOT, Reader, Shm, Writer};
use crate::wire::{Config, LayerConfig};
use crate::{
    ConsumerKind, Frame, FrameError, MAX_VIEW_COUNT, Names, ReadError, Version, active_consumers,
    win32,
};

fn names(test: &str) -> Names {
    Names::new(
        &format!("okb-test.v2.{test}.{}", std::process::id()),
        Version {
            major: 1,
            minor: 0,
            patch: 0,
            build: 0,
        },
    )
}

fn reader(names: &Names, luid: u64) -> Reader<impl FnMut()> {
    Reader::new(names, ConsumerKind::OpenXrD3d11, luid, || {}).expect("reader")
}

fn frame_err(r: Result<Frame, ReadError>) -> FrameError {
    match r {
        Err(ReadError::Frame(e)) => e,
        Err(e) => panic!("unexpected {e:?}"),
        Ok(f) => panic!("unexpected frame {f:?}"),
    }
}

fn layer(id: u64) -> LayerConfig {
    LayerConfig {
        layer_id: id,
        vr_enabled: true.into(),
        ..LayerConfig::default()
    }
}

/// Submits a frame whose config, layers and fence value all carry the same `n`.
fn submit(w: &mut Writer, n: u64, layers: usize, texture: u64, fence: u64) {
    let info = w.begin_frame();
    let config = Config {
        global_input_layer_id: n,
        ..Config::default()
    };
    let layers = vec![layer(n); layers];
    w.submit_frame(&info, &config, &layers, texture, fence);
}

/// A second view of the mapping (the reader keeps its own), and the slot `latest` points at.
fn latest_slot(names: &Names) -> (Shm, usize) {
    let shm = Shm::open(&names.frames).unwrap();
    let latest = shm.header().latest.load(Ordering::Acquire);
    assert_ne!(latest, NO_SLOT);
    (shm, latest as usize)
}

#[test]
fn round_trip_single_frame() {
    let names = names("roundtrip");
    let texture = win32::create_event();
    let fence = win32::create_event();
    let mut w = Writer::new(&names, 7).unwrap();
    let config = Config {
        global_input_layer_id: 3,
        ..Config::default()
    };
    let layers = [layer(10), layer(11)];
    let info = w.begin_frame();
    w.submit_frame(
        &info,
        &config,
        &layers,
        win32::raw(&texture),
        win32::raw(&fence),
    );

    let mut r = reader(&names, 7);
    assert!(r.has_feeder());
    let f = r.maybe_get().expect("frame");
    assert!(win32::same_object(f.texture, win32::raw(&texture)));
    assert!(win32::same_object(f.fence, win32::raw(&fence)));
    assert_eq!(f.config, config);
    assert_eq!(f.layers, layers);
    assert_eq!(f.fence_in, info.fence_out);
    assert_eq!(f.index, info.texture_index);
    assert_eq!(r.frame_count(), 1);
    assert_eq!(w.frame_count(), 1);
    assert_ne!(active_consumers::get(&names).open_xr_d3d11, 0);

    // Same foreign handles: no re-duplication, so the local values are stable.
    let again = r.maybe_get().expect("frame");
    assert_eq!((again.texture, again.fence), (f.texture, f.fence));
}

#[test]
fn latest_slot_wins() {
    let names = names("latest");
    let texture = win32::create_event();
    let fence = win32::create_event();
    let (t, f) = (win32::raw(&texture), win32::raw(&fence));
    let mut w = Writer::new(&names, 1).unwrap();
    let mut r = reader(&names, 1);
    // More frames than slots, so the slots wrap.
    for n in 1..=7 {
        submit(&mut w, n, 1, t, f);
        let frame = r.maybe_get().expect("frame");
        assert_eq!(frame.config.global_input_layer_id, n);
        assert_eq!(u64::from(frame.index), n % 2);
    }
}

#[test]
fn index_comes_from_the_slots_frame_number() {
    let names = names("slotindex");
    let texture = win32::create_event();
    let t = win32::raw(&texture);
    let mut w = Writer::new(&names, 1).unwrap();
    let mut r = reader(&names, 1);
    submit(&mut w, 1, 1, t, t);
    // The header has moved on (as between the writer's `latest` and `frame_number` stores);
    // the frame in the slot is still frame 1, texture 1.
    let (shm, _) = latest_slot(&names);
    shm.header().frame_number.store(2, Ordering::Release);
    let f = r.maybe_get().expect("frame");
    assert_eq!(f.index, 1);
    assert_eq!(f.config.global_input_layer_id, 1);
}

/// A reader that snapshotted writer A's header must not pair it with writer B's frame: the
/// session, GPU and feeder process come from the slot, copied with the frame.
#[test]
fn session_fields_come_from_the_slot() {
    let names = names("slotsession");
    let texture = win32::create_event();
    let t = win32::raw(&texture);
    let calls = Cell::new(0);
    let mut r = Reader::new(&names, ConsumerKind::Viewer, 2, || {
        calls.set(calls.get() + 1);
    })
    .unwrap();
    let mut a = Writer::new(&names, 1).unwrap();
    a.process_id = 0;
    submit(&mut a, 1, 1, t, t);
    assert_eq!(frame_err(r.maybe_get()), FrameError::IncorrectGpu);
    assert_eq!(calls.get(), 1);

    let (shm, _) = latest_slot(&names);
    let h = shm.header();
    let a_fields = (
        h.session_id.load(Ordering::Acquire),
        h.gpu_luid.load(Ordering::Acquire),
        h.feeder_process_id.load(Ordering::Acquire),
    );
    let mut b = Writer::new(&names, 2).unwrap();
    submit(&mut b, 2, 1, t, t);
    // The header still shows A, as a reader that read it before B started would see it.
    h.session_id.store(a_fields.0, Ordering::Release);
    h.gpu_luid.store(a_fields.1, Ordering::Release);
    h.feeder_process_id.store(a_fields.2, Ordering::Release);

    let f = r.maybe_get().expect("B's frame with B's session");
    assert_eq!(f.config.global_input_layer_id, 2);
    assert!(win32::same_object(f.texture, t));
    assert_eq!(calls.get(), 2);
    drop(b);
    drop(a);
}

#[test]
fn session_change_fires_callback_once() {
    let names = names("session");
    let calls = Cell::new(0);
    let mut r = Reader::new(&names, ConsumerKind::Viewer, 5, || {
        calls.set(calls.get() + 1);
    })
    .unwrap();
    let mut w = Writer::new(&names, 5).unwrap();

    submit(&mut w, 1, 0, 0, 0);
    assert_eq!(frame_err(r.maybe_get()), FrameError::NoLayers);
    submit(&mut w, 2, 0, 0, 0);
    assert_eq!(frame_err(r.maybe_get()), FrameError::NoLayers);
    assert_eq!(calls.get(), 1);

    w.detach();
    assert_eq!(frame_err(r.maybe_get()), FrameError::NoFeeder);
    assert_eq!(calls.get(), 1);
    submit(&mut w, 3, 0, 0, 0);
    assert_eq!(frame_err(r.maybe_get()), FrameError::NoLayers);
    assert_eq!(calls.get(), 2);
}

#[test]
fn error_precedence_matches_v1() {
    let names = names("precedence");
    let mut wrong = reader(&names, 1);
    let mut right = reader(&names, 2);
    assert_eq!(frame_err(wrong.maybe_get()), FrameError::NoFeeder);

    let mut w = Writer::new(&names, 2).unwrap();
    w.submit_empty_frame();
    assert!(!wrong.has_feeder());
    assert_eq!(frame_err(wrong.maybe_get()), FrameError::NoFeeder);

    submit(&mut w, 1, 0, 0, 0);
    assert_eq!(frame_err(wrong.maybe_get()), FrameError::IncorrectGpu);
    assert_eq!(frame_err(right.maybe_get()), FrameError::NoLayers);

    // A dead feeder pid can't be opened for duplication.
    let ghost = Names {
        frames: format!("{}-ghost", names.frames),
        ..names.clone()
    };
    let mut ghost_w = Writer::new(&ghost, 2).unwrap();
    ghost_w.process_id = 0;
    submit(&mut ghost_w, 1, 1, 0x1234, 0x5678);
    assert_eq!(
        frame_err(reader(&ghost, 2).maybe_get()),
        FrameError::UnusableHandles
    );
}

#[test]
fn detach_means_no_feeder() {
    let names = names("detach");
    let mut w = Writer::new(&names, 1).unwrap();
    let mut r = reader(&names, 1);
    submit(&mut w, 1, 0, 0, 0);
    assert!(r.has_feeder());
    w.detach();
    assert!(!r.has_feeder());
    assert_eq!(frame_err(r.maybe_get()), FrameError::NoFeeder);
    assert_eq!(r.shm.header().latest.load(Ordering::Acquire), NO_SLOT);
    assert_eq!(r.frame_count(), 0);

    // Dropping the writer detaches too.
    submit(&mut w, 2, 0, 0, 0);
    assert!(r.has_feeder());
    drop(w);
    assert!(!r.has_feeder());
}

#[test]
fn submit_reasserts_feeder_attached() {
    let names = names("reassert");
    let mut w = Writer::new(&names, 1).unwrap();
    let r = reader(&names, 1);
    submit(&mut w, 1, 0, 0, 0);
    assert!(r.has_feeder());
    let (other, _) = latest_slot(&names);
    // Another handle clears the flag, as a second writer's detach would.
    other.header().flags.store(0, Ordering::Release);
    assert!(!r.has_feeder());
    submit(&mut w, 2, 0, 0, 0);
    assert!(r.has_feeder());
    other.header().flags.store(0, Ordering::Release);
    w.submit_empty_frame();
    assert!(r.has_feeder());
}

#[test]
fn odd_seq_reads_as_torn() {
    let names = names("odd");
    let texture = win32::create_event();
    let mut w = Writer::new(&names, 1).unwrap();
    let mut r = reader(&names, 1);
    let t = win32::raw(&texture);
    submit(&mut w, 1, 1, t, t);
    let (shm, slot) = latest_slot(&names);
    let seq = shm.seq(slot);
    let even = seq.load(Ordering::Acquire);
    seq.store(even + 1, Ordering::Release);
    assert_eq!(frame_err(r.maybe_get()), FrameError::Torn);
    seq.store(even + 2, Ordering::Release);
    r.maybe_get().expect("frame once seq is even again");
}

#[test]
fn seq_change_during_copy_reads_as_torn() {
    let names = names("midcopy");
    let texture = win32::create_event();
    let mut w = Writer::new(&names, 1).unwrap();
    let mut r = reader(&names, 1);
    let t = win32::raw(&texture);
    submit(&mut w, 1, 1, t, t);
    r.after_copy = |shm, slot| {
        shm.seq(slot).fetch_add(2, Ordering::AcqRel);
    };
    assert_eq!(frame_err(r.maybe_get()), FrameError::Torn);
    r.after_copy = |_, _| {};
    r.maybe_get().expect("frame without the injected change");
}

#[test]
fn reader_never_blocks_while_writer_stalled() {
    let names = names("stalled");
    let texture = win32::create_event();
    let mut w = Writer::new(&names, 1).unwrap();
    let mut r = reader(&names, 1);
    let t = win32::raw(&texture);
    submit(&mut w, 1, 1, t, t);
    // The writer is parked inside the slot readers are pointed at: `seq` stays odd forever.
    let (shm, slot) = latest_slot(&names);
    let seq = shm.seq(slot);
    seq.fetch_add(1, Ordering::AcqRel);

    let start = Instant::now();
    let torn = (0..1000)
        .filter(|_| matches!(r.maybe_get(), Err(ReadError::Frame(FrameError::Torn))))
        .count();
    let elapsed = start.elapsed();
    assert_eq!(torn, 1000);
    assert!(elapsed < Duration::from_millis(50), "took {elapsed:?}");
}

#[test]
fn concurrent_stress_never_yields_mixed_frame() {
    let names = names("stress");
    let stop = std::sync::atomic::AtomicBool::new(false);
    let (accepted, torn) = std::thread::scope(|s| {
        let writer_names = names.clone();
        let stop = &stop;
        s.spawn(move || {
            let texture = win32::create_event();
            let fence = win32::create_event();
            let (t, f) = (win32::raw(&texture), win32::raw(&fence));
            let mut w = Writer::new(&writer_names, 1).unwrap();
            while !stop.load(Ordering::Relaxed) {
                // fence_out, the config and every layer carry the same number.
                let info = w.begin_frame();
                let n = info.fence_out as u64;
                let config = Config {
                    global_input_layer_id: n,
                    ..Config::default()
                };
                w.submit_frame(&info, &config, &[layer(n); MAX_VIEW_COUNT], t, f);
            }
        });
        let reader = s.spawn(|| {
            let mut r = reader(&names, 1);
            let (mut accepted, mut torn) = (0u64, 0u64);
            let end = Instant::now() + Duration::from_secs(2);
            while Instant::now() < end {
                match r.maybe_get() {
                    Ok(frame) => {
                        let n = frame.config.global_input_layer_id;
                        assert_eq!(frame.fence_in as u64, n, "mixed frame");
                        assert_eq!(frame.layers.len(), MAX_VIEW_COUNT, "mixed frame");
                        assert!(frame.layers.iter().all(|l| l.layer_id == n), "mixed frame");
                        // Frame n (no empty frames here) uses texture n % 2.
                        assert_eq!(u64::from(frame.index), n % 2, "another frame's index");
                        accepted += 1;
                    }
                    Err(ReadError::Frame(FrameError::Torn)) => torn += 1,
                    Err(ReadError::Frame(FrameError::NoFeeder)) => {}
                    Err(e) => panic!("unexpected {e:?}"),
                }
            }
            (accepted, torn)
        });
        // Stop the writer before unwrapping, so a failed reader can't leave the scope hanging.
        let result = reader.join();
        stop.store(true, Ordering::Relaxed);
        result.unwrap()
    });
    println!("accepted {accepted}, torn {torn}");
    assert!(accepted >= 1000, "only {accepted} frames accepted");
}

#[test]
fn heartbeat_stamps_without_publishing() {
    let names = names("heartbeat");
    let mut w = Writer::new(&names, 7).unwrap();
    submit(&mut w, 1, 1, 0, 0);
    let r = reader(&names, 7);
    let (shm, latest) = latest_slot(&names);
    let (count, hb) = (r.frame_count(), r.heartbeat_ns());
    assert_ne!(hb, 0);
    let start = win32::steady_clock_now_ns();
    while win32::steady_clock_now_ns() == start {
        std::hint::spin_loop();
    }
    w.heartbeat();
    assert!(r.heartbeat_ns() > hb);
    assert_eq!(r.frame_count(), count);
    assert_eq!(shm.header().latest.load(Ordering::Acquire) as usize, latest);
}

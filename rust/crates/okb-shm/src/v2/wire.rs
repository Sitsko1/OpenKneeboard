//! `#[repr(C)]` v2 wire types. Every header field is atomic: a writer may restart or detach
//! at any time while readers look.

use core::sync::atomic::{AtomicI64, AtomicU32, AtomicU64};

pub use crate::wire::{Frame, HeaderFlags};

pub const MAGIC: u64 = u64::from_le_bytes(*b"OKBshmV2");
pub const VERSION: u32 = 2;
/// `Header::latest` value meaning "no frame published yet".
pub const NO_SLOT: u32 = u32::MAX;
/// Frame slots: `latest` is the readable one, the writer fills the next, the third is spare
/// (the previous frame).
pub const SLOT_COUNT: usize = 3;

/// The session fields here are for diagnostics; readers use the copies in `SlotData`.
///
/// A new writer stores `gpu_luid`, `session_id`, `feeder_process_id`, `version` and `magic`,
/// then sets `HeaderFlags::FEEDER_ATTACHED` in `flags` last (Release); readers check
/// `FEEDER_ATTACHED` first (Acquire).
#[repr(C, align(8))]
pub struct Header {
    pub magic: AtomicU64,
    pub version: AtomicU32,
    /// `HeaderFlags` bits.
    pub flags: AtomicU32,
    pub gpu_luid: AtomicU64,
    pub session_id: AtomicU64,
    pub feeder_process_id: AtomicU32,
    /// Slot index of the newest complete frame, or `NO_SLOT`.
    pub latest: AtomicU32,
    pub frame_number: AtomicU64,
    /// Steady-clock nanoseconds, stamped on every submit.
    pub heartbeat_ns: AtomicI64,
}

/// What a slot publishes; written and copied as one unit inside the seqlock window, so the
/// session fields always belong to the writer that wrote `frame`.
#[repr(C, align(8))]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct SlotData {
    /// The frame's number; its texture index is `frame_number % SWAPCHAIN_LENGTH`.
    pub frame_number: u64,
    pub session_id: u64,
    pub gpu_luid: u64,
    /// The process `frame`'s handles belong to.
    pub feeder_process_id: u32,
    /// Explicit, so every byte is initialized.
    pub padding: [u8; 4],
    pub frame: Frame,
}

/// `seq` is odd while the writer is inside `data`, even (and changed) once it is complete.
#[repr(C, align(8))]
pub struct Slot {
    pub seq: AtomicU64,
    pub data: SlotData,
}

#[repr(C, align(8))]
pub struct SharedData {
    pub header: Header,
    pub slots: [Slot; SLOT_COUNT],
}

pub const SHM_SIZE: usize = size_of::<SharedData>();

// Identical on x86_64 and i686 (checked by `v2_layout_identical_x86_x64` on both targets).
const _: () = {
    assert!(size_of::<Header>() == 56);
    assert!(size_of::<SlotData>() == 1520);
    assert!(size_of::<Slot>() == 1528);
    assert!(SHM_SIZE == 4640);
};

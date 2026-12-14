//! Lock-free SHM wire format v2. See `docs/internals/shm-v2.md`.

pub mod wire;
pub use wire::*;
mod reader;
mod writer;
pub use reader::Reader;
use shm::Shm;
pub use writer::Writer;

/// The v2 mapping: atomics through shared references, the frame payload only through
/// volatile copies (the seqlock decides whether a copy is kept).
mod shm {
    #![allow(unsafe_code)]

    use std::io;
    use std::mem::MaybeUninit;
    use std::sync::atomic::AtomicU64;

    use super::{Header, SHM_SIZE, SharedData, SlotData};
    use crate::win32::Mapping;

    pub(crate) struct Shm(Mapping);

    impl Shm {
        pub(crate) fn open(name: &str) -> io::Result<Self> {
            Ok(Self(Mapping::open(name, SHM_SIZE)?.0))
        }

        fn data(&self) -> *mut SharedData {
            self.0.as_ptr().cast()
        }

        pub(crate) fn header(&self) -> &Header {
            // SAFETY: the view is page-aligned, `SHM_SIZE` bytes and lives as long as `self`.
            // `Header` is atomics only, so a shared reference stays sound while other
            // processes write it, and every bit pattern is a valid value.
            unsafe { &(*self.data()).header }
        }

        /// # Panics
        /// If `slot >= SLOT_COUNT`.
        pub(crate) fn seq(&self, slot: usize) -> &AtomicU64 {
            // SAFETY: as in `header`; `slots[slot]` is bounds-checked. Only the atomic `seq` is
            // referenced, never the non-atomic `data` beside it.
            unsafe { &(*self.data()).slots[slot].seq }
        }

        /// Seqlock step 3 (writer): the caller has made `seq` odd.
        ///
        /// # Panics
        /// If `slot >= SLOT_COUNT`.
        pub(crate) fn write_data(&self, slot: usize, data: &SlotData) {
            // SAFETY: in bounds (checked), aligned, writable view. No reference to the data
            // exists; readers copy it concurrently with `read_volatile` and discard what the
            // seqlock flags as torn.
            unsafe { (&raw mut (*self.data()).slots[slot].data).write_volatile(*data) }
        }

        /// Seqlock steps 3 and 4 (reader): a deliberately racy copy, kept only if `unchanged`
        /// (the fence and second `seq` load) says the writer did not touch the slot meanwhile.
        ///
        /// # Panics
        /// If `slot >= SLOT_COUNT`.
        pub(crate) fn read_data(
            &self,
            slot: usize,
            unchanged: impl FnOnce() -> bool,
        ) -> Option<SlotData> {
            // SAFETY: in bounds (checked), aligned, readable view. Reading into `MaybeUninit`
            // makes no validity claim about bytes a concurrent writer may be changing.
            let copy = unsafe {
                (&raw const (*self.data()).slots[slot].data)
                    .cast::<MaybeUninit<SlotData>>()
                    .read_volatile()
            };
            // SAFETY: `unchanged` proved the writer left the slot alone during the copy, so it
            // is the complete data the writer published. (`SlotData` is plain old data, valid for
            // every bit pattern anyway; the check is about consistency, not validity.)
            unchanged().then(|| unsafe { copy.assume_init() })
        }
    }
}

#[cfg(test)]
mod tests;

#[cfg(test)]
mod layout_tests {
    use super::*;
    use core::mem::{align_of, offset_of, size_of};

    /// Pinned numbers: the same on x86_64 and i686 (the test runs on both).
    #[test]
    fn v2_layout_identical_x86_x64() {
        assert_eq!(offset_of!(Header, magic), 0);
        assert_eq!(offset_of!(Header, version), 8);
        assert_eq!(offset_of!(Header, flags), 12);
        assert_eq!(offset_of!(Header, gpu_luid), 16);
        assert_eq!(offset_of!(Header, session_id), 24);
        assert_eq!(offset_of!(Header, feeder_process_id), 32);
        assert_eq!(offset_of!(Header, latest), 36);
        assert_eq!(offset_of!(Header, frame_number), 40);
        assert_eq!(offset_of!(Header, heartbeat_ns), 48);
        assert_eq!(size_of::<Header>(), 56);
        assert_eq!(align_of::<Header>(), 8);

        assert_eq!(offset_of!(Slot, seq), 0);
        assert_eq!(offset_of!(Slot, data), 8);
        assert_eq!(offset_of!(Slot, data.frame_number), 8);
        assert_eq!(offset_of!(Slot, data.session_id), 16);
        assert_eq!(offset_of!(Slot, data.gpu_luid), 24);
        assert_eq!(offset_of!(Slot, data.feeder_process_id), 32);
        assert_eq!(offset_of!(Slot, data.padding), 36);
        assert_eq!(offset_of!(Slot, data.frame), 40);
        assert_eq!(size_of::<SlotData>(), 1520);
        assert_eq!(size_of::<Slot>(), 1528);
        assert_eq!(align_of::<Slot>(), 8);

        assert_eq!(offset_of!(SharedData, header), 0);
        assert_eq!(offset_of!(SharedData, slots), 56);
        assert_eq!(SHM_SIZE, 4640);
        assert_eq!(SHM_SIZE, size_of::<SharedData>());
    }

    /// Compile-time proxy for `is_lock_free` (unstable). 8-byte alignment matters on i686, where
    /// plain `u64` is 4-aligned.
    /// `AtomicU64::is_lock_free` is unstable; `target_has_atomic` is set only when the target
    /// has native atomics of that width (`cmpxchg8b` on i686), which covers all three types.
    #[test]
    fn atomics_are_lock_free() {
        const { assert!(cfg!(target_has_atomic = "64")) };
        const { assert!(cfg!(target_has_atomic = "32")) };
        assert_eq!(align_of::<core::sync::atomic::AtomicU64>(), 8);
        assert_eq!(align_of::<core::sync::atomic::AtomicI64>(), 8);
    }

    #[test]
    fn magic_is_okbshmv2() {
        assert_eq!(&MAGIC.to_le_bytes(), b"OKBshmV2");
        assert_eq!(VERSION, 2);
    }
}

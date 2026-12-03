//! Lock-free SHM wire format v2. See `docs/internals/shm-v2.md`.

pub mod wire;
pub use wire::*;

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
        assert_eq!(offset_of!(Slot, frame), 8);
        assert_eq!(size_of::<Slot>(), 1496);
        assert_eq!(align_of::<Slot>(), 8);

        assert_eq!(offset_of!(SharedData, header), 0);
        assert_eq!(offset_of!(SharedData, slots), 56);
        assert_eq!(SHM_SIZE, 4544);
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

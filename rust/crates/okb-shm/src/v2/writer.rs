//! v2 frame writer: lock-free, publishing through the seqlock in
//! `docs/internals/shm-v2.md`.

use std::sync::atomic::{Ordering, fence};

use super::{MAGIC, NO_SLOT, SLOT_COUNT, Shm, SlotData, VERSION};
use crate::win32::{session_id, steady_clock_now_ns};
use crate::wire::{Config, FixedSizeHandle, Frame, HeaderFlags, LayerConfig};
use crate::{MAX_VIEW_COUNT, Names, NextFrameInfo, SWAPCHAIN_LENGTH};

/// The feeder side of the v2 SHM. One writer per mapping (assumed, not enforced); it never
/// waits on readers.
pub struct Writer {
    shm: Shm,
    pub(super) process_id: u32,
    gpu_luid: u64,
    session_id: u64,
    attached: bool,
    ready_read_fence_value: i64,
}

impl Writer {
    /// `None` if the mapping can't be opened. `names` must already be v2 (`Names::v2`).
    pub fn new(names: &Names, gpu_luid: u64) -> Option<Self> {
        let mut w = Self {
            shm: Shm::open(&names.frames).ok()?,
            process_id: std::process::id(),
            gpu_luid,
            session_id: 0,
            attached: false,
            ready_read_fence_value: 0,
        };
        // Also clears a killed writer's FEEDER_ATTACHED.
        w.detach();
        Some(w)
    }

    /// The texture index and fence value for the next `submit_frame`.
    pub fn begin_frame(&mut self) -> NextFrameInfo {
        self.ready_read_fence_value += 1;
        NextFrameInfo {
            texture_index: ((self.frame_count() + 1) % SWAPCHAIN_LENGTH as u64) as u8,
            fence_out: self.ready_read_fence_value,
        }
    }

    /// # Panics
    /// If `layers.len() > MAX_VIEW_COUNT`, or `info` isn't from the latest `begin_frame`.
    pub fn submit_frame(
        &mut self,
        info: &NextFrameInfo,
        config: &Config,
        layers: &[LayerConfig],
        texture: u64,
        fence: u64,
    ) {
        assert!(
            layers.len() <= MAX_VIEW_COUNT,
            "Asked to publish {} layers, but max is {MAX_VIEW_COUNT}",
            layers.len()
        );
        let index = (self.frame_count() + 1) % SWAPCHAIN_LENGTH as u64;
        assert_eq!(index, u64::from(info.texture_index));
        assert_eq!(self.ready_read_fence_value, info.fence_out);

        let mut frame = Frame {
            texture: FixedSizeHandle(texture),
            fence: FixedSizeHandle(fence),
            ready_read_fence_value: info.fence_out,
            config: *config,
            layer_count: layers.len() as u32,
            ..Frame::default()
        };
        frame.layers[..layers.len()].copy_from_slice(layers);
        self.publish(&frame);
        if !self.attached {
            self.attach();
        }
    }

    /// Publishes a frame with no layers; does not attach the feeder.
    pub fn submit_empty_frame(&mut self) {
        self.publish(&Frame::default());
    }

    /// Stamps `heartbeat_ns` and nothing else: no frame is published.
    pub fn heartbeat(&self) {
        self.shm
            .header()
            .heartbeat_ns
            .store(steady_clock_now_ns(), Ordering::Release);
    }

    /// Readers see no feeder until the next `submit_frame`, which starts a new session.
    pub fn detach(&mut self) {
        let h = self.shm.header();
        h.flags.store(0, Ordering::Release);
        h.latest.store(NO_SLOT, Ordering::Release);
        h.frame_number.store(0, Ordering::Release);
        self.session_id = session_id();
        self.attached = false;
    }

    pub fn frame_count(&self) -> u64 {
        self.shm.header().frame_number.load(Ordering::Acquire)
    }

    /// Test-only: starts a write into the next slot and never finishes it, as a writer killed
    /// mid-write would.
    #[cfg(feature = "test-helpers")]
    pub fn stall_mid_write_for_tests(&mut self) {
        let seq = self.shm.seq(self.next_slot());
        seq.store(seq.load(Ordering::Relaxed) | 1, Ordering::Relaxed);
        fence(Ordering::Release);
    }

    /// Test-only: makes the slot readers are pointed at look mid-write (`seq` odd), so the next
    /// read is `Torn`. For tests that only reach the writer through a C ABI handle.
    #[cfg(feature = "test-helpers")]
    pub fn tear_latest_for_tests(&mut self) {
        let latest = self.shm.header().latest.load(Ordering::Relaxed);
        assert_ne!(latest, NO_SLOT, "nothing published");
        self.shm
            .seq(latest as usize % SLOT_COUNT)
            .fetch_or(1, Ordering::Release);
    }

    fn next_slot(&self) -> usize {
        match self.shm.header().latest.load(Ordering::Relaxed) {
            NO_SLOT => 0,
            latest => (latest as usize + 1) % SLOT_COUNT,
        }
    }

    /// The seqlock write protocol.
    fn publish(&self, frame: &Frame) {
        let slot = self.next_slot();
        let seq = self.shm.seq(slot);
        // `| 1`: a killed writer may have left `seq` odd; it must still only grow.
        let odd = seq.load(Ordering::Relaxed) | 1;
        let h = self.shm.header();
        let frame_number = h.frame_number.load(Ordering::Relaxed) + 1;
        seq.store(odd, Ordering::Relaxed);
        // Keeps the slot writes from moving before the odd store.
        fence(Ordering::Release);
        self.shm.write_data(
            slot,
            &SlotData {
                frame_number,
                session_id: self.session_id,
                gpu_luid: self.gpu_luid,
                feeder_process_id: self.process_id,
                padding: [0; 4],
                frame: *frame,
            },
        );
        seq.store(odd + 1, Ordering::Release);

        h.latest.store(slot as u32, Ordering::Release);
        h.frame_number.store(frame_number, Ordering::Release);
        h.heartbeat_ns
            .store(steady_clock_now_ns(), Ordering::Release);
        if self.attached {
            // Re-asserted every frame, as v1 did; never before the first slot is published.
            h.flags
                .fetch_or(HeaderFlags::FEEDER_ATTACHED, Ordering::Release);
        }
    }

    /// The attach protocol: every field first, `FEEDER_ATTACHED` last.
    fn attach(&mut self) {
        let h = self.shm.header();
        h.gpu_luid.store(self.gpu_luid, Ordering::Relaxed);
        h.session_id.store(self.session_id, Ordering::Relaxed);
        h.feeder_process_id
            .store(self.process_id, Ordering::Relaxed);
        h.version.store(VERSION, Ordering::Relaxed);
        h.magic.store(MAGIC, Ordering::Relaxed);
        h.flags
            .store(HeaderFlags::FEEDER_ATTACHED, Ordering::Release);
        self.attached = true;
    }
}

impl Drop for Writer {
    fn drop(&mut self) {
        self.detach();
    }
}

//! v2 frame reader: lock-free, reading through the seqlock in
//! `docs/internals/shm-v2.md`. `maybe_get` never waits, sleeps, spins or retries.

use std::io;
use std::sync::atomic::{Ordering, fence};

use super::{MAGIC, NO_SLOT, SLOT_COUNT, Shm, SlotData, VERSION};
use crate::active_consumers::{self, ConsumerKind};
use crate::frame::SessionResources;
use crate::win32::{open_process_for_dup, raw};
use crate::wire::HeaderFlags;
use crate::{Frame, FrameError, MAX_VIEW_COUNT, Names, ReadError, SWAPCHAIN_LENGTH};

/// The consumer side of the v2 SHM.
pub struct Reader<F: FnMut()> {
    pub(super) shm: Shm,
    names: Names,
    kind: ConsumerKind,
    gpu_luid: u64,
    on_session_changed: F,
    session_id: u64,
    session: SessionResources,
    /// Test hook: runs between the frame copy and the second `seq` load.
    #[cfg(test)]
    pub(super) after_copy: fn(&Shm, usize),
}

impl<F: FnMut()> Reader<F> {
    /// `None` if the mapping can't be opened. `names` must already be v2 (`Names::v2`).
    pub fn new(
        names: &Names,
        kind: ConsumerKind,
        gpu_luid: u64,
        on_session_changed: F,
    ) -> Option<Self> {
        Some(Self {
            shm: Shm::open(&names.frames).ok()?,
            names: names.clone(),
            kind,
            gpu_luid,
            on_session_changed,
            session_id: u64::MAX,
            session: SessionResources::default(),
            #[cfg(test)]
            after_copy: |_, _| {},
        })
    }

    /// `FEEDER_ATTACHED` first (Acquire), then magic and version.
    pub fn has_feeder(&self) -> bool {
        let h = self.shm.header();
        h.flags.load(Ordering::Acquire) & HeaderFlags::FEEDER_ATTACHED != 0
            && h.magic.load(Ordering::Relaxed) == MAGIC
            && h.version.load(Ordering::Relaxed) == VERSION
    }

    /// Checks feeder, then `Torn`, then session, GPU and layers.
    pub fn maybe_get(&mut self) -> Result<Frame, ReadError> {
        if !self.has_feeder() {
            return Err(FrameError::NoFeeder.into());
        }
        // Everything below comes from this one validated copy, never from the header.
        let snap = self.read()?;
        let index = texture_index(&snap);

        let previous = self.session_id;
        // A failed duplication skips `on_session_changed`.
        self.update_session(&snap)
            .map_err(ReadError::DuplicateHandle)?;
        if self.session_id != previous {
            (self.on_session_changed)();
        }

        if snap.gpu_luid != self.gpu_luid {
            return Err(FrameError::IncorrectGpu.into());
        }

        active_consumers::set(&self.names, self.kind);

        let frame = &snap.frame;
        if frame.layer_count == 0 {
            return Err(FrameError::NoLayers.into());
        }

        let [Some(texture), Some(fence)] = self.session.frames[index]
            .each_ref()
            .map(|h| h.mine.as_ref())
        else {
            return Err(FrameError::UnusableHandles.into());
        };

        Ok(Frame {
            config: frame.config,
            // Clamped: the count is peer-written.
            layers: frame.layers[..(frame.layer_count as usize).min(MAX_VIEW_COUNT)].to_vec(),
            texture: raw(texture),
            fence: raw(fence),
            fence_in: frame.ready_read_fence_value,
            index: index as u8,
        })
    }

    pub fn frame_count(&self) -> u64 {
        self.shm.header().frame_number.load(Ordering::Acquire)
    }

    /// The writer's last heartbeat stamp (`steady_clock_now_ns`); 0 if it has never stamped.
    pub fn heartbeat_ns(&self) -> i64 {
        self.shm.header().heartbeat_ns.load(Ordering::Acquire)
    }

    /// The seqlock read protocol; `Torn` instead of any retry.
    fn read(&self) -> Result<SlotData, FrameError> {
        let h = self.shm.header();
        let latest = h.latest.load(Ordering::Acquire);
        if latest == NO_SLOT {
            // Detached since the `has_feeder` check.
            return Err(FrameError::NoFeeder);
        }
        let slot = latest as usize % SLOT_COUNT;

        let seq = self.shm.seq(slot);
        let s1 = seq.load(Ordering::Acquire);
        if s1 & 1 != 0 {
            return Err(FrameError::Torn);
        }
        self.shm
            .read_data(slot, || {
                #[cfg(test)]
                (self.after_copy)(&self.shm, slot);
                fence(Ordering::Acquire);
                seq.load(Ordering::Relaxed) == s1
            })
            .ok_or(FrameError::Torn)
    }

    /// Updates the session handles from the slot copy.
    fn update_session(&mut self, snap: &SlotData) -> io::Result<()> {
        if snap.session_id != self.session_id {
            self.session = SessionResources::default();
            self.session_id = snap.session_id;
        }
        if self.session_id == 0 {
            return Ok(());
        }
        if self.session.feeder.is_none() {
            self.session.feeder = open_process_for_dup(snap.feeder_process_id);
        }
        let Some(feeder) = &self.session.feeder else {
            return Ok(());
        };
        if snap.frame.layer_count == 0 {
            // Nothing to render, and the handles may not be valid.
            return Ok(());
        }
        let [texture, fence] = &mut self.session.frames[texture_index(snap)];
        texture.update(feeder, snap.frame.texture.0)?;
        fence.update(feeder, snap.frame.fence.0)
    }
}

/// `Frame::index`: `frame_number % SWAPCHAIN_LENGTH`, from the slot's own frame number.
fn texture_index(data: &SlotData) -> usize {
    (data.frame_number % SWAPCHAIN_LENGTH as u64) as usize
}

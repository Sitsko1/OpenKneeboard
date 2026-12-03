//! v2 frame reader: v1's `Reader` with the cross-process mutex replaced by the seqlock in
//! `docs/internals/shm-v2.md`. `maybe_get` never waits, sleeps, spins or retries.

use std::io;
use std::sync::atomic::{Ordering, fence};

use super::{MAGIC, NO_SLOT, SLOT_COUNT, Shm, VERSION};
use crate::active_consumers::{self, ConsumerKind};
use crate::reader::SessionResources;
use crate::win32::{open_process_for_dup, raw};
use crate::wire::{self, HeaderFlags};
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

/// One consistent read: the header fields of the session and the frame from `latest`.
struct Snapshot {
    session_id: u64,
    gpu_luid: u64,
    feeder_process_id: u32,
    /// The texture index (`Frame::index`).
    index: usize,
    frame: wire::Frame,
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

    /// v1 `maybe_get` with the same check order, plus `Torn` before the session handling.
    pub fn maybe_get(&mut self) -> Result<Frame, ReadError> {
        if !self.has_feeder() {
            return Err(FrameError::NoFeeder.into());
        }
        let snap = self.read()?;

        let previous = self.session_id;
        // As in v1, a failed duplication skips `on_session_changed`.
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

        let [Some(texture), Some(fence)] = self.session.frames[snap.index]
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
            index: snap.index as u8,
        })
    }

    pub fn frame_count(&self) -> u64 {
        self.shm.header().frame_number.load(Ordering::Acquire)
    }

    /// The seqlock read protocol; `Torn` instead of any retry.
    ///
    /// `frame_number` is loaded around the copy too: the writer publishes frame `n` into slot
    /// `(n - 1) % SLOT_COUNT` (both restart together on attach), so an unchanged `frame_number`
    /// that matches `latest` gives the texture index `n % SWAPCHAIN_LENGTH`. A mismatch is a
    /// frame published mid-read, so `Torn` too.
    fn read(&self) -> Result<Snapshot, FrameError> {
        let h = self.shm.header();
        let session_id = h.session_id.load(Ordering::Relaxed);
        let gpu_luid = h.gpu_luid.load(Ordering::Relaxed);
        let feeder_process_id = h.feeder_process_id.load(Ordering::Relaxed);
        let frame_number = h.frame_number.load(Ordering::Acquire);
        let latest = h.latest.load(Ordering::Acquire);
        if latest == NO_SLOT {
            // Detached since the `has_feeder` check.
            return Err(FrameError::NoFeeder);
        }
        let slot = latest as usize;
        if frame_number == 0 || slot != ((frame_number - 1) % SLOT_COUNT as u64) as usize {
            return Err(FrameError::Torn);
        }

        let seq = self.shm.seq(slot);
        let s1 = seq.load(Ordering::Acquire);
        if s1 & 1 != 0 {
            return Err(FrameError::Torn);
        }
        let frame = self
            .shm
            .read_frame(slot, || {
                #[cfg(test)]
                (self.after_copy)(&self.shm, slot);
                fence(Ordering::Acquire);
                seq.load(Ordering::Relaxed) == s1
                    && h.frame_number.load(Ordering::Relaxed) == frame_number
                    && h.session_id.load(Ordering::Relaxed) == session_id
            })
            .ok_or(FrameError::Torn)?;
        Ok(Snapshot {
            session_id,
            gpu_luid,
            feeder_process_id,
            index: (frame_number % SWAPCHAIN_LENGTH as u64) as usize,
            frame,
        })
    }

    /// v1 `update_session`, from a snapshot instead of the locked header.
    fn update_session(&mut self, snap: &Snapshot) -> io::Result<()> {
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
        let [texture, fence] = &mut self.session.frames[snap.index];
        texture.update(feeder, snap.frame.texture.0)?;
        fence.update(feeder, snap.frame.fence.0)
    }
}

//! Types shared by the v2 reader and writer: what a read returns and the per-session handle
//! cache.

use std::io;

use crate::SWAPCHAIN_LENGTH;
use crate::win32::{OwnedHandle, duplicate_handle};
use crate::wire::{Config, LayerConfig};

/// Why a read produced no frame.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FrameError {
    IncorrectGpu,
    NoFeeder,
    NoLayers,
    UnusableHandles,
    /// The frame was overwritten while being read; try again next frame.
    Torn,
}

/// Why [`crate::v2::Reader::maybe_get`] returned no frame.
#[derive(Debug)]
pub enum ReadError {
    Frame(FrameError),
    /// `DuplicateHandle` failed.
    DuplicateHandle(io::Error),
}

impl From<FrameError> for ReadError {
    fn from(e: FrameError) -> Self {
        Self::Frame(e)
    }
}

/// A frame read from the SHM. `texture` and `fence` are raw values of handles owned by the
/// reader; they stay valid until the next session change or until the reader is dropped.
#[derive(Clone, Debug, PartialEq)]
pub struct Frame {
    pub config: Config,
    pub layers: Vec<LayerConfig>,
    pub texture: u64,
    pub fence: u64,
    pub fence_in: i64,
    pub index: u8,
}

/// The `Writer::begin_frame` result.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct NextFrameInfo {
    pub texture_index: u8,
    pub fence_out: i64,
}

/// A handle from the feeder process and its duplicate in this one.
#[derive(Default)]
pub(crate) struct IpcHandle {
    foreign: u64,
    pub(crate) mine: Option<OwnedHandle>,
}

impl IpcHandle {
    pub(crate) fn update(&mut self, from: &OwnedHandle, foreign: u64) -> io::Result<()> {
        if foreign == self.foreign && self.mine.is_some() {
            return Ok(());
        }
        self.foreign = foreign;
        // Release the old handle before `DuplicateHandle` writes the new one.
        self.mine = None;
        self.mine = Some(duplicate_handle(from, foreign)?);
        Ok(())
    }
}

/// The feeder process and duplicated handles for the current session.
#[derive(Default)]
pub(crate) struct SessionResources {
    pub(crate) feeder: Option<OwnedHandle>,
    /// `[texture, fence]` per swapchain slot.
    pub(crate) frames: [[IpcHandle; 2]; SWAPCHAIN_LENGTH],
}

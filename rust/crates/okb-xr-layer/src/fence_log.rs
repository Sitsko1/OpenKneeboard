//! Logs a failure to open, import or poll the app's fence once, so a
//! kneeboard that never appears leaves a trace without flooding the debug
//! stream at one line per frame.
#![forbid(unsafe_code)]

use std::collections::HashSet;
use std::fmt::Display;

use okb_shm::Frame;

/// One per backend `ShmClient`. The layer is never disabled by these
/// failures: a transient one keeps retrying every frame.
#[derive(Default)]
pub(crate) struct FenceLog {
    seen: HashSet<(u8, u64, &'static str)>,
    /// Lines written, for the tests.
    #[cfg(test)]
    pub(crate) logged: usize,
}

impl FenceLog {
    /// Logs one debug-stream line for each distinct `(frame.index,
    /// frame.fence, kind)`; repeats are silent.
    pub(crate) fn once(
        &mut self,
        backend: &str,
        frame: &Frame,
        kind: &'static str,
        error: impl Display,
    ) {
        if self.seen.insert((frame.index, frame.fence, kind)) {
            #[cfg(test)]
            {
                self.logged += 1;
            }
            crate::log(&format!(
                "{backend}: {kind} for frame index {} fence handle {:#x}: {error}",
                frame.index, frame.fence
            ));
        }
    }
}

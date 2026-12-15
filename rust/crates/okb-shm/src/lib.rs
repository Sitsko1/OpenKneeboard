//! OpenKneeboard shared-memory (SHM) wire protocol.

/// Number of frame slots in the SHM swapchain.
///
/// Mirrors `Config::SHMSwapchainLength` in
/// `src/lib/include/OpenKneeboard/config.in.hpp`.
pub const SWAPCHAIN_LENGTH: usize = 2;

/// Maximum number of views (kneeboard layers) in one SHM frame.
///
/// Mirrors `MaxViewCount` in `src/lib/include/OpenKneeboard/config.in.hpp`.
pub const MAX_VIEW_COUNT: usize = 16;

pub mod active_consumers;
mod frame;
mod names;
pub mod v2;
mod win32;
pub mod wire;
pub use active_consumers::ConsumerKind;
pub use frame::{Frame, FrameError, NextFrameInfo, ReadError};
pub use names::{Names, Version};
pub use win32::steady_clock_now_ns;

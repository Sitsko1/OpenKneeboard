//! Resource limits for plugins. The single place these values live.

use std::time::Duration;

/// Linear memory per plugin: 64 MiB.
pub const MEMORY_LIMIT_BYTES: usize = 64 * 1024 * 1024;
/// Period of the host thread that ticks the engine epoch.
pub const EPOCH_TICK: Duration = Duration::from_millis(10);
/// Plugin code time allowed per call (host I/O time excluded).
pub const CALL_BUDGET: Duration = Duration::from_millis(100);
/// Events queued per plugin.
pub const QUEUE_CAPACITY: usize = 256;
/// Smallest allowed `set-timer-interval`.
pub const MIN_TIMER_INTERVAL: Duration = Duration::from_millis(100);
/// Timeout for one HTTP request.
pub const HTTP_TIMEOUT: Duration = Duration::from_secs(10);
/// Largest accepted HTTP response body: 8 MiB.
pub const HTTP_MAX_RESPONSE_BYTES: usize = 8 * 1024 * 1024;

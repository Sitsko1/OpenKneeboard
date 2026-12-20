//! Resource limits for plugins. The single place these values live.

use std::time::Duration;

/// Linear memory per plugin, summed over all its memories: 64 MiB.
pub const MEMORY_LIMIT_BYTES: usize = 64 * 1024 * 1024;
/// Period of the host thread that ticks the engine epoch.
pub const EPOCH_TICK: Duration = Duration::from_millis(10);
/// Plugin code time allowed per call (host I/O time excluded).
pub const CALL_BUDGET: Duration = Duration::from_millis(100);
/// Host time (all host imports: HTTP, filesystem, clocks, ...) that one call
/// may have excluded from `CALL_BUDGET`. Bounded so that host calls cannot
/// stretch a call without limit: one HTTP request at its full timeout, plus a
/// budget's worth of short host calls.
pub const MAX_HOST_TIME_PER_CALL: Duration = HTTP_TIMEOUT.saturating_add(CALL_BUDGET);
/// Events queued per plugin.
pub const QUEUE_CAPACITY: usize = 256;
/// Smallest allowed `set-timer-interval`.
pub const MIN_TIMER_INTERVAL: Duration = Duration::from_millis(100);
/// Timeout for one HTTP request.
pub const HTTP_TIMEOUT: Duration = Duration::from_secs(10);
/// Largest accepted HTTP response body: 8 MiB.
pub const HTTP_MAX_RESPONSE_BYTES: usize = 8 * 1024 * 1024;
/// Largest single log message from a guest's stdout or stderr: 4 KiB.
pub const MAX_LOG_BYTES: usize = 4096;
// The four bounds below are at least 4x what the test guests need, measured by
// running them with ever lower limits: `minimal`, `no-ui` and `storage` need
// at most 4 core instances, 1 memory, 2 tables and 128 table elements; `full`
// (filesystem and HTTP linked, one HTTP fetch) needs 3 instances, 1 memory,
// 2 tables and 138 table elements.

/// Core instances per plugin (a component is several core instances).
pub const MAX_INSTANCES: usize = 32;
/// Linear memories per plugin; the 64 MiB cap is shared by all of them.
pub const MAX_MEMORIES: usize = 4;
/// Tables per plugin.
pub const MAX_TABLES: usize = 8;
/// Elements per table.
pub const MAX_TABLE_ELEMENTS: usize = 640;

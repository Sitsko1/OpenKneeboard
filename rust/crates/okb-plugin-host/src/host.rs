//! The production entry point: one worker thread per plugin, each owning its
//! `Store`, fed by a bounded queue. Nothing on `PluginHandle` except `stop`
//! blocks the caller.

use std::cell::Cell;
use std::fmt;
use std::path::Path;
use std::sync::mpsc::{self, RecvTimeoutError};
use std::sync::{Arc, Condvar, Mutex, MutexGuard, RwLock};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use wasmtime::Engine;
use wasmtime::component::Component;

use crate::instance::{EpochTicker, PluginInstance, StopReason};
use crate::queue::{Event, Push, Queue};
use crate::validate::{ValidationError, validate_component};
use crate::{Permissions, bindings, limits, new_engine};

/// Severity of a plugin log line.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LogLevel {
    Debug,
    Info,
    Warn,
    Error,
}

impl From<bindings::openkneeboard::plugin::host::LogLevel> for LogLevel {
    fn from(level: bindings::openkneeboard::plugin::host::LogLevel) -> Self {
        use bindings::openkneeboard::plugin::host::LogLevel as Wit;
        match level {
            Wit::Debug => Self::Debug,
            Wit::Info => Self::Info,
            Wit::Warn => Self::Warn,
            Wit::Error => Self::Error,
        }
    }
}

/// Where a plugin's output goes. Called from worker threads (and, for
/// rejections, from the caller's thread), so implementations must not block.
pub trait PluginSink: Send + Sync {
    fn post_to_page(&self, page: u64, message: String);
    fn post_to_all_pages(&self, message: String);
    fn page_reply(&self, request: u64, result: Result<String, String>);
    /// Called exactly once per started plugin, after the last `page_reply`.
    /// No sink call is made during or after `stopped` (the host holds a lock
    /// while calling the sink), so an embedder may free its context there.
    /// Sink callbacks must not block and must not re-enter the plugin handle:
    /// that would deadlock.
    fn stopped(&self, reason: &StopReason);
    /// A plugin log line: from `host.log`, or the guest's stdout (Info) and
    /// stderr (Warn). May be called from any thread, not only the plugin's
    /// worker: stdout/stderr lines come from wasmtime-wasi's shared runtime
    /// thread. Stdout/stderr lines still in flight when the plugin stops may
    /// be dropped.
    fn log(&self, level: LogLevel, message: &str);
}

/// Why `PluginHandle::page_message` refused a request. The sink is not called
/// for it: the error is the request's one answer.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PageRejected {
    /// The queue is full of events that cannot be dropped.
    Busy,
    /// The plugin has stopped.
    Stopped,
}

impl fmt::Display for PageRejected {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(match self {
            Self::Busy => "busy",
            Self::Stopped => "plugin stopped",
        })
    }
}

impl std::error::Error for PageRejected {}

/// What to run and what it may do.
pub struct PluginSpec {
    pub id: String,
    pub wasm_path: std::path::PathBuf,
    pub data_dir: std::path::PathBuf,
    pub permissions: Permissions,
}

/// Why `Host::start` failed. The plugin is not running and `stopped` is not called.
#[derive(Debug)]
pub enum StartError {
    Io(std::io::Error),
    Validation(ValidationError),
    Instantiate(String),
    Start(StopReason),
}

impl fmt::Display for StartError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Io(e) => write!(f, "cannot read the plugin: {e}"),
            Self::Validation(e) => write!(f, "invalid plugin: {e:?}"),
            Self::Instantiate(e) => write!(f, "cannot instantiate the plugin: {e}"),
            Self::Start(reason) => write!(f, "plugin failed to start: {reason}"),
        }
    }
}

impl std::error::Error for StartError {}

const LIMITER_DEAD: &str = "CPU limiter unavailable";

/// How long `PluginHandle::stop` waits for the worker.
const JOIN_TIMEOUT: Duration =
    Duration::from_millis(limits::CALL_BUDGET.as_millis() as u64 * 2 + 1000);

/// The engine and the epoch ticker shared by all plugins.
pub struct Host {
    engine: Engine,
    ticker: Arc<EpochTicker>,
}

impl Host {
    pub fn new() -> wasmtime::Result<Self> {
        let engine = new_engine()?;
        let ticker = Arc::new(EpochTicker::start(engine.clone()));
        Ok(Self { engine, ticker })
    }

    /// Validates and starts a plugin; returns once its `start` has succeeded.
    pub fn start(
        &self,
        spec: PluginSpec,
        sink: Arc<dyn PluginSink>,
    ) -> Result<PluginHandle, StartError> {
        if !self.ticker.is_alive() {
            return Err(StartError::Start(StopReason::Trap(LIMITER_DEAD.into())));
        }
        let bytes = std::fs::read(&spec.wasm_path).map_err(StartError::Io)?;
        validate_component(&self.engine, &bytes, &spec.permissions)
            .map_err(StartError::Validation)?;
        if spec.permissions.storage_plugin_dir {
            std::fs::create_dir_all(&spec.data_dir).map_err(StartError::Io)?;
        }
        // ponytail: compiled twice (validate compiles too); share it if startup time matters.
        let component = Component::from_binary(&self.engine, &bytes)
            .map_err(|e| StartError::Instantiate(format!("{e:#}")))?;

        let shared = Arc::new(Shared {
            inner: Mutex::new(Inner {
                queue: Queue::new(limits::QUEUE_CAPACITY),
                closed: false,
            }),
            wake: Condvar::new(),
            sink: Arc::new(GuardedSink::new(sink)),
            pages: Arc::default(),
            dcs_allowed: spec.permissions.sim_dcs_read,
        });
        let (started_tx, started_rx) = mpsc::channel();
        let (done_tx, done_rx) = mpsc::channel::<()>();
        let worker = {
            let shared = shared.clone();
            let engine = self.engine.clone();
            let ticker = self.ticker.clone();
            let permissions = spec.permissions;
            let data_dir = spec.data_dir;
            std::thread::Builder::new()
                .name(thread_name(&spec.id))
                .spawn(move || {
                    let _done = done_tx; // dropped when the thread ends
                    worker_main(
                        &shared,
                        &engine,
                        &component,
                        &permissions,
                        &data_dir,
                        &ticker,
                        started_tx,
                    );
                })
                .map_err(StartError::Io)?
        };
        match started_rx.recv() {
            Ok(Ok(())) => Ok(PluginHandle {
                shared,
                worker: Some(Worker {
                    thread: worker,
                    done: done_rx,
                }),
            }),
            Ok(Err(e)) => {
                let _ = worker.join();
                Err(e)
            }
            Err(_) => {
                let _ = worker.join();
                Err(StartError::Instantiate("plugin worker died".into()))
            }
        }
    }
}

struct Inner {
    queue: Queue,
    /// No more events are accepted: the worker finished or was detached.
    closed: bool,
}

struct Shared {
    inner: Mutex<Inner>,
    wake: Condvar,
    sink: Arc<GuardedSink>,
    pages: Arc<Mutex<Vec<u64>>>,
    dcs_allowed: bool,
}

impl Shared {
    fn lock(&self) -> MutexGuard<'_, Inner> {
        self.inner.lock().unwrap_or_else(|e| e.into_inner())
    }

    /// Queues `event`. A page request that cannot be queued is returned as an
    /// error and never reaches the sink; other events are silently dropped.
    fn enqueue(&self, event: Event) -> Result<(), PageRejected> {
        let is_page = matches!(event, Event::Page { .. });
        let mut inner = self.lock();
        if inner.closed {
            return if is_page {
                Err(PageRejected::Stopped)
            } else {
                Ok(())
            };
        }
        match inner.queue.push(event) {
            Push::Queued => {
                self.wake.notify_one();
                Ok(())
            }
            Push::Rejected(_) if is_page => Err(PageRejected::Busy),
            Push::Rejected(_) => Ok(()),
        }
    }

    /// Closes the queue, rejects what is pending and reports `reason` unless
    /// someone already did.
    fn close(&self, reason: StopReason) {
        let pending = {
            let mut inner = self.lock();
            inner.closed = true;
            inner.queue.drain()
        };
        for event in pending {
            if let Event::Page { request, .. } = event {
                self.sink.page_reply(request, Err("plugin stopped".into()));
            }
        }
        self.sink.stopped(&reason);
    }

    /// Asks the worker to stop without waiting behind the backlog: queued page
    /// requests are rejected, other queued events discarded, then `Stop` queued.
    fn request_stop(&self) {
        // `Stop` goes in only once a pass finds nothing left to reject, so
        // every rejection is delivered before the worker can report `stopped`.
        loop {
            let pending = {
                let mut inner = self.lock();
                if inner.closed {
                    return;
                }
                let pending = inner.queue.drain();
                if pending.is_empty() {
                    inner.queue.push(Event::Stop);
                    self.wake.notify_one();
                    return;
                }
                pending
            };
            for event in pending {
                if let Event::Page { request, .. } = event {
                    self.sink.page_reply(request, Err("plugin stopped".into()));
                }
            }
        }
    }
}

/// Forwards to the real sink until `stopped` has been delivered. Forwards hold
/// a read lock and `stopped` the write lock, so no call overlaps or follows
/// `stopped`: `stopped` waits for calls in progress.
struct GuardedSink {
    inner: Arc<dyn PluginSink>,
    /// True once `stopped` has been delivered.
    stopped: RwLock<bool>,
}

impl GuardedSink {
    fn new(inner: Arc<dyn PluginSink>) -> Self {
        Self {
            inner,
            stopped: RwLock::new(false),
        }
    }

    fn forward(&self, f: impl FnOnce(&dyn PluginSink)) {
        let stopped = self.stopped.read().unwrap_or_else(|e| e.into_inner());
        if !*stopped {
            f(&*self.inner);
        }
    }
}

impl PluginSink for GuardedSink {
    fn post_to_page(&self, page: u64, message: String) {
        self.forward(|s| s.post_to_page(page, message));
    }
    fn post_to_all_pages(&self, message: String) {
        self.forward(|s| s.post_to_all_pages(message));
    }
    fn page_reply(&self, request: u64, result: Result<String, String>) {
        self.forward(|s| s.page_reply(request, result));
    }
    fn stopped(&self, reason: &StopReason) {
        let mut stopped = self.stopped.write().unwrap_or_else(|e| e.into_inner());
        if !*stopped {
            *stopped = true;
            self.inner.stopped(reason);
        }
    }
    fn log(&self, level: LogLevel, message: &str) {
        self.forward(|s| s.log(level, message));
    }
}

/// Reports a stop if the worker exits without having closed (a panic), first
/// answering the request that was in flight.
struct CloseOnExit<'a> {
    shared: &'a Shared,
    in_flight: &'a Cell<Option<u64>>,
}

impl Drop for CloseOnExit<'_> {
    fn drop(&mut self) {
        // A panicking sink must not abort the process from inside unwinding.
        use std::panic::{AssertUnwindSafe, catch_unwind};
        if let Some(request) = self.in_flight.take() {
            let _ = catch_unwind(AssertUnwindSafe(|| {
                self.shared
                    .sink
                    .page_reply(request, Err("plugin stopped".into()));
            }));
        }
        let _ = catch_unwind(AssertUnwindSafe(|| {
            self.shared
                .close(StopReason::Trap("plugin worker panicked".into()));
        }));
    }
}

/// A thread name from a plugin id: `Builder::name` panics on NUL bytes.
fn thread_name(id: &str) -> String {
    let id: String = id
        .chars()
        .map(|c| if c.is_control() { '_' } else { c })
        .take(32)
        .collect();
    format!("okb-plugin-{id}")
}

/// `set-timer-interval` state: the interval (clamped) and the next deadline.
#[derive(Default)]
struct Timer {
    interval: Option<Duration>,
    deadline: Option<Instant>,
}

impl Timer {
    fn set(&mut self, ms: u32) {
        let interval =
            (ms != 0).then(|| Duration::from_millis(u64::from(ms)).max(limits::MIN_TIMER_INTERVAL));
        if interval != self.interval {
            self.interval = interval;
            self.deadline = interval.map(|i| Instant::now() + i);
        }
    }

    /// True when the deadline has passed; the next one is one interval later.
    fn fire(&mut self, now: Instant) -> bool {
        match (self.interval, self.deadline) {
            (Some(interval), Some(deadline)) if now >= deadline => {
                self.deadline = Some((deadline + interval).max(now));
                true
            }
            _ => false,
        }
    }
}

/// Runs one guest call unless the CPU limiter has died, in which case no guest
/// code runs unbounded.
fn guarded<T>(
    ticker: &EpochTicker,
    call: impl FnOnce() -> Result<T, StopReason>,
) -> Result<T, StopReason> {
    if ticker.is_alive() {
        call()
    } else {
        Err(StopReason::Trap(LIMITER_DEAD.into()))
    }
}

fn worker_main(
    shared: &Shared,
    engine: &Engine,
    component: &Component,
    permissions: &Permissions,
    data_dir: &Path,
    ticker: &EpochTicker,
    started: mpsc::Sender<Result<(), StartError>>,
) {
    let mut instance = match PluginInstance::new(
        engine,
        component,
        permissions,
        data_dir,
        shared.sink.clone(),
        shared.pages.clone(),
    ) {
        Ok(instance) => instance,
        Err(reason) => {
            let _ = started.send(Err(StartError::Instantiate(reason.to_string())));
            return;
        }
    };
    if let Err(reason) = guarded(ticker, || instance.call_start()) {
        let _ = started.send(Err(StartError::Start(reason)));
        return;
    }
    let mut timer = Timer::default();
    timer.set(instance.timer_interval_ms());
    if started.send(Ok(())).is_err() {
        return;
    }
    let in_flight = Cell::new(None);
    let _close_on_exit = CloseOnExit {
        shared,
        in_flight: &in_flight,
    };

    loop {
        let event = {
            let mut inner = shared.lock();
            loop {
                if inner.closed {
                    return; // detached by a timed-out stop
                }
                let now = Instant::now();
                if timer.fire(now) && !inner.queue.has_timer() {
                    inner.queue.push(Event::Timer);
                }
                if let Some(event) = inner.queue.pop() {
                    break event;
                }
                inner = match timer.deadline {
                    Some(deadline) => {
                        shared
                            .wake
                            .wait_timeout(inner, deadline.saturating_duration_since(now))
                            .unwrap_or_else(|e| e.into_inner())
                            .0
                    }
                    None => shared.wake.wait(inner).unwrap_or_else(|e| e.into_inner()),
                };
            }
        };
        let outcome = match event {
            Event::Stop => {
                let reason = guarded(ticker, || instance.call_stop())
                    .err()
                    .unwrap_or(StopReason::Requested);
                shared.close(reason);
                return;
            }
            Event::Page {
                page,
                request,
                message,
            } => {
                in_flight.set(Some(request));
                let result = guarded(ticker, || instance.call_on_page_message(page, &message));
                in_flight.take();
                match result {
                    Ok(result) => {
                        shared.sink.page_reply(request, result);
                        Ok(())
                    }
                    Err(reason) => {
                        shared
                            .sink
                            .page_reply(request, Err("plugin stopped".into()));
                        Err(reason)
                    }
                }
            }
            Event::Dcs { name, payload } => {
                guarded(ticker, || instance.call_on_dcs_event(&name, &payload))
            }
            Event::Timer => guarded(ticker, || instance.call_on_timer()),
        };
        if let Err(reason) = outcome {
            shared.close(reason);
            return;
        }
        timer.set(instance.timer_interval_ms());
    }
}

struct Worker {
    thread: JoinHandle<()>,
    /// Disconnects when the worker thread ends.
    done: mpsc::Receiver<()>,
}

/// A running plugin. Every method but `stop` only enqueues.
pub struct PluginHandle {
    shared: Arc<Shared>,
    worker: Option<Worker>,
}

impl PluginHandle {
    /// Queues a page request. Every request gets exactly one answer: this
    /// `Err` (the sink is not called), or one later `sink.page_reply` (the
    /// plugin's reply, or `Err("plugin stopped")` if it stopped first).
    pub fn page_message(
        &self,
        page: u64,
        request: u64,
        message: String,
    ) -> Result<(), PageRejected> {
        self.shared.enqueue(Event::Page {
            page,
            request,
            message,
        })
    }

    /// Queues a DCS event; dropped without `sim.dcs.read`.
    pub fn dcs_event(&self, name: String, payload: String) {
        if self.shared.dcs_allowed {
            let _ = self.shared.enqueue(Event::Dcs { name, payload });
        }
    }

    /// Sets what `ui.pages` returns.
    pub fn set_pages(&self, pages: Vec<u64>) {
        *self.shared.pages.lock().unwrap_or_else(|e| e.into_inner()) = pages;
    }

    /// Stops the plugin and waits up to `CALL_BUDGET * 2 + 1 s` for its worker.
    /// A worker stuck in a host call is detached; `stopped(Requested)` is
    /// reported either way.
    pub fn stop(mut self) {
        self.shutdown();
    }

    fn shutdown(&mut self) {
        let Some(worker) = self.worker.take() else {
            return;
        };
        self.shared.request_stop();
        match worker.done.recv_timeout(JOIN_TIMEOUT) {
            Err(RecvTimeoutError::Timeout) => self.shared.close(StopReason::Requested),
            _ => {
                let _ = worker.thread.join();
            }
        }
    }
}

impl Drop for PluginHandle {
    fn drop(&mut self) {
        self.shutdown();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[derive(Default)]
    struct Calls(Mutex<Vec<&'static str>>);

    impl PluginSink for Calls {
        fn post_to_page(&self, _: u64, _: String) {
            self.0.lock().unwrap().push("post_to_page");
        }
        fn post_to_all_pages(&self, _: String) {
            self.0.lock().unwrap().push("post_to_all_pages");
        }
        fn page_reply(&self, _: u64, _: Result<String, String>) {
            self.0.lock().unwrap().push("page_reply");
        }
        fn stopped(&self, _: &StopReason) {
            self.0.lock().unwrap().push("stopped");
        }
        fn log(&self, _: LogLevel, _: &str) {
            self.0.lock().unwrap().push("log");
        }
    }

    #[test]
    fn nothing_reaches_the_sink_after_stopped() {
        let calls = Arc::new(Calls::default());
        let guarded = GuardedSink::new(calls.clone());
        guarded.log(LogLevel::Info, "before");
        guarded.page_reply(1, Ok(String::new()));
        guarded.stopped(&StopReason::Requested);
        guarded.stopped(&StopReason::CpuBudget);
        guarded.page_reply(2, Ok(String::new()));
        guarded.log(LogLevel::Info, "after");
        guarded.post_to_page(1, String::new());
        guarded.post_to_all_pages(String::new());
        assert_eq!(*calls.0.lock().unwrap(), ["log", "page_reply", "stopped"]);
    }

    struct SlowLog(Mutex<Vec<&'static str>>);

    impl PluginSink for SlowLog {
        fn post_to_page(&self, _: u64, _: String) {}
        fn post_to_all_pages(&self, _: String) {}
        fn page_reply(&self, _: u64, _: Result<String, String>) {}
        fn stopped(&self, _: &StopReason) {
            self.0.lock().unwrap().push("stopped");
        }
        fn log(&self, _: LogLevel, _: &str) {
            self.0.lock().unwrap().push("log_begin");
            std::thread::sleep(Duration::from_millis(200));
            self.0.lock().unwrap().push("log_end");
        }
    }

    #[test]
    fn stopped_waits_for_a_call_in_progress() {
        let sink = Arc::new(SlowLog(Mutex::default()));
        let guarded = Arc::new(GuardedSink::new(sink.clone()));
        let logger = {
            let guarded = guarded.clone();
            std::thread::spawn(move || guarded.log(LogLevel::Info, "x"))
        };
        while sink.0.lock().unwrap().is_empty() {
            std::thread::yield_now();
        }
        guarded.stopped(&StopReason::Requested);
        logger.join().unwrap();
        guarded.log(LogLevel::Info, "late");
        assert_eq!(*sink.0.lock().unwrap(), ["log_begin", "log_end", "stopped"]);
    }

    #[test]
    fn thread_name_survives_nul_and_long_ids() {
        assert_eq!(thread_name("a\0b\n"), "okb-plugin-a_b_");
        assert_eq!(
            thread_name(&"x".repeat(500)).len(),
            "okb-plugin-".len() + 32
        );
        std::thread::Builder::new()
            .name(thread_name("evil\0id"))
            .spawn(|| {})
            .unwrap()
            .join()
            .unwrap();
    }
}

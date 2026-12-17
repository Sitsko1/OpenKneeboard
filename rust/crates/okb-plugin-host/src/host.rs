//! The production entry point: one worker thread per plugin, each owning its
//! `Store`, fed by a bounded queue. Nothing on `PluginHandle` except `stop`
//! blocks the caller.

use std::fmt;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{self, RecvTimeoutError};
use std::sync::{Arc, Condvar, Mutex, MutexGuard};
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
    /// After `stopped`, no further calls reach the sink.
    fn stopped(&self, reason: &StopReason);
    fn log(&self, level: LogLevel, message: &str);
}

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
        // ponytail: compiled twice (validate compiles too); share it if startup time matters.
        let component = Component::from_binary(&self.engine, &bytes)
            .map_err(|e| StartError::Instantiate(format!("{e:#}")))?;

        let shared = Arc::new(Shared {
            inner: Mutex::new(Inner {
                queue: Queue::new(limits::QUEUE_CAPACITY),
                closed: false,
            }),
            wake: Condvar::new(),
            sink: Arc::new(GuardedSink {
                inner: sink,
                stopped: AtomicBool::new(false),
            }),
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
            std::thread::Builder::new()
                .name(thread_name(&spec.id))
                .spawn(move || {
                    let _done = done_tx; // dropped when the thread ends
                    worker_main(
                        &shared,
                        &engine,
                        &component,
                        &permissions,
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

    fn enqueue(&self, event: Event) {
        let rejected = {
            let mut inner = self.lock();
            if inner.closed {
                Some((event, "plugin stopped"))
            } else {
                match inner.queue.push(event) {
                    Push::Queued => {
                        self.wake.notify_one();
                        None
                    }
                    Push::Rejected(event) => Some((event, "busy")),
                }
            }
        };
        if let Some((Event::Page { request, .. }, why)) = rejected {
            // Straight to the embedder: a request made after the stop still
            // gets its answer, and this runs on the caller's thread, not the
            // worker's, so the after-`stopped` guard does not apply.
            self.sink.inner.page_reply(request, Err(why.into()));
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

/// Forwards to the real sink until `stopped` has been delivered; afterwards
/// every call is dropped, so a worker still running after a detach cannot
/// reach the embedder. (A call already in progress when `stopped` is delivered
/// still completes.)
struct GuardedSink {
    inner: Arc<dyn PluginSink>,
    stopped: AtomicBool,
}

impl GuardedSink {
    fn live(&self) -> bool {
        !self.stopped.load(Ordering::SeqCst)
    }
}

impl PluginSink for GuardedSink {
    fn post_to_page(&self, page: u64, message: String) {
        if self.live() {
            self.inner.post_to_page(page, message);
        }
    }
    fn post_to_all_pages(&self, message: String) {
        if self.live() {
            self.inner.post_to_all_pages(message);
        }
    }
    fn page_reply(&self, request: u64, result: Result<String, String>) {
        if self.live() {
            self.inner.page_reply(request, result);
        }
    }
    fn stopped(&self, reason: &StopReason) {
        if !self.stopped.swap(true, Ordering::SeqCst) {
            self.inner.stopped(reason);
        }
    }
    fn log(&self, level: LogLevel, message: &str) {
        if self.live() {
            self.inner.log(level, message);
        }
    }
}

/// Reports a stop if the worker exits without having closed (a panic).
struct CloseOnExit<'a>(&'a Shared);

impl Drop for CloseOnExit<'_> {
    fn drop(&mut self) {
        // A panicking sink must not abort the process from inside unwinding.
        let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
            self.0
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
    ticker: &EpochTicker,
    started: mpsc::Sender<Result<(), StartError>>,
) {
    let mut instance = match PluginInstance::new(
        engine,
        component,
        permissions,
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
    let _close_on_exit = CloseOnExit(shared);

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
            } => match guarded(ticker, || instance.call_on_page_message(page, &message)) {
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
            },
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
    /// Queues a page request; the answer arrives through `sink.page_reply`
    /// (`Err("busy")` when the queue is full, `Err("plugin stopped")` after a stop).
    pub fn page_message(&self, page: u64, request: u64, message: String) {
        self.shared.enqueue(Event::Page {
            page,
            request,
            message,
        });
    }

    /// Queues a DCS event; dropped without `sim.dcs.read`.
    pub fn dcs_event(&self, name: String, payload: String) {
        if self.shared.dcs_allowed {
            self.shared.enqueue(Event::Dcs { name, payload });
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
        let guarded = GuardedSink {
            inner: calls.clone(),
            stopped: AtomicBool::new(false),
        };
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

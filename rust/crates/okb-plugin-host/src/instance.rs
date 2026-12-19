//! One plugin component instance: store, linker, memory cap and CPU budget.

use std::fmt;
use std::path::Path;
use std::pin::Pin;
use std::sync::{Arc, Mutex};
use std::task::{Context, Poll};
use std::time::{Duration, Instant};

use wasmtime::component::{Component, HasSelf, Linker, ResourceTable};
use wasmtime::{
    CallHook, Engine, ResourceLimiter, Store, StoreLimits, StoreLimitsBuilder, Trap, UpdateDeadline,
};
use wasmtime_wasi::cli::{IsTerminal, StdoutStream, WasiCliView};
use wasmtime_wasi::{FsPerms, WasiCtx, WasiCtxView, WasiView};
use wasmtime_wasi_http::{WasiHttpCtx, WasiHttpCtxView, WasiHttpView};

use crate::bindings;
use crate::host::{LogLevel, PluginSink};
use crate::{Permissions, limits};

/// Why a plugin was stopped. After any of these the instance is unusable.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum StopReason {
    /// The user or host asked for the stop.
    Requested,
    /// The mission ended (reserved for phase 3b).
    MissionEnded,
    /// Linear memory hit the per-plugin cap.
    OutOfMemory,
    /// One call used more than the CPU budget.
    CpuBudget,
    /// Any other trap, with its message.
    Trap(String),
}

impl fmt::Display for StopReason {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Requested => f.write_str("stopped"),
            Self::MissionEnded => f.write_str("mission ended"),
            Self::OutOfMemory => f.write_str("ran out of memory"),
            Self::CpuBudget => f.write_str("took too long"),
            Self::Trap(message) => write!(f, "crashed: {message}"),
        }
    }
}

impl std::error::Error for StopReason {}

/// Starts a thread that increments the engine epoch every `EPOCH_TICK`; the
/// thread is stopped and joined on drop. Epoch deadlines only fire while a
/// ticker is running.
pub struct EpochTicker {
    stop: Option<std::sync::mpsc::Sender<()>>,
    thread: Option<std::thread::JoinHandle<()>>,
}

impl EpochTicker {
    pub fn start(engine: Engine) -> Self {
        let (stop, rx) = std::sync::mpsc::channel::<()>();
        let thread = std::thread::spawn(move || {
            // The sender is never used to send: dropping it disconnects.
            while let Err(std::sync::mpsc::RecvTimeoutError::Timeout) =
                rx.recv_timeout(limits::EPOCH_TICK)
            {
                engine.increment_epoch();
            }
        });
        Self {
            stop: Some(stop),
            thread: Some(thread),
        }
    }
}

impl EpochTicker {
    /// Whether the ticker thread is still running. If it died, epochs stop and
    /// no CPU budget is enforced: the host must check this and stop plugins
    /// (or restart the ticker) rather than keep running them unbounded.
    pub fn is_alive(&self) -> bool {
        self.thread.as_ref().is_some_and(|t| !t.is_finished())
    }
}

impl Drop for EpochTicker {
    fn drop(&mut self) {
        drop(self.stop.take());
        if let Some(thread) = self.thread.take() {
            let _ = thread.join();
        }
    }
}

/// The per-plugin resource limits.
///
/// `StoreLimits::memory_size` caps each memory on its own, so the total across
/// all memories is tracked here instead; `StoreLimits` supplies the count and
/// table-size bounds. A refused grow is a trap, and `limit_exceeded` records
/// that the trap came from a limit, so it maps to `OutOfMemory` without
/// string-matching wasmtime's message.
struct Limiter {
    inner: StoreLimits,
    /// Bytes of linear memory granted so far, across all memories.
    memory_total: usize,
    limit_exceeded: bool,
}

impl Limiter {
    fn new() -> Self {
        Self {
            inner: StoreLimitsBuilder::new()
                .instances(limits::MAX_INSTANCES)
                .memories(limits::MAX_MEMORIES)
                .tables(limits::MAX_TABLES)
                .table_elements(limits::MAX_TABLE_ELEMENTS)
                .trap_on_grow_failure(true)
                .build(),
            memory_total: 0,
            limit_exceeded: false,
        }
    }
}

impl ResourceLimiter for Limiter {
    fn memory_growing(
        &mut self,
        current: usize,
        desired: usize,
        maximum: Option<usize>,
    ) -> wasmtime::Result<bool> {
        let total = self
            .memory_total
            .saturating_sub(current)
            .saturating_add(desired);
        if total > limits::MEMORY_LIMIT_BYTES {
            self.limit_exceeded = true;
            wasmtime::bail!("memory limit exceeded: {total} bytes in total");
        }
        let result = self.inner.memory_growing(current, desired, maximum);
        match result {
            Ok(true) => self.memory_total = total,
            _ => self.limit_exceeded = true,
        }
        result
    }

    fn memory_grow_failed(&mut self, error: wasmtime::Error) -> wasmtime::Result<()> {
        self.limit_exceeded = true;
        self.inner.memory_grow_failed(error)
    }

    fn table_growing(
        &mut self,
        current: usize,
        desired: usize,
        maximum: Option<usize>,
    ) -> wasmtime::Result<bool> {
        let result = self.inner.table_growing(current, desired, maximum);
        if !matches!(result, Ok(true)) {
            self.limit_exceeded = true;
        }
        result
    }

    fn table_grow_failed(&mut self, error: wasmtime::Error) -> wasmtime::Result<()> {
        self.limit_exceeded = true;
        self.inner.table_grow_failed(error)
    }

    fn instances(&self) -> usize {
        self.inner.instances()
    }

    fn tables(&self) -> usize {
        self.inner.tables()
    }

    fn memories(&self) -> usize {
        self.inner.memories()
    }
}

/// Per-instance host state.
struct State {
    wasi: WasiCtx,
    http: WasiHttpCtx,
    http_hooks: crate::http::Hooks,
    table: ResourceTable,
    sink: Arc<dyn PluginSink>,
    /// The last `set_pages` list, returned by `ui.pages`.
    pages: Arc<Mutex<Vec<u64>>>,
    timer_interval_ms: u32,
    limiter: Limiter,
    budget: Budget,
}

/// The guest's stdout or stderr: complete lines (or 4 KiB chunks) go to
/// `sink.log` at `level`. Clones share one buffer.
///
/// Runs on wasmtime-wasi's shared runtime thread, not the plugin worker, so
/// `sink.log` is called off-thread and lines still queued when the plugin
/// stops can be dropped. A guest cannot flood it: wasmtime-wasi buffers at
/// most 8 KiB of unwritten output per stream and the guest blocks past that,
/// and one message is capped at 4 KiB (`limits::MAX_LOG_BYTES`).
#[derive(Clone)]
struct LogStream {
    sink: Arc<dyn PluginSink>,
    level: LogLevel,
    line: Arc<Mutex<Vec<u8>>>,
}

impl LogStream {
    fn new(sink: Arc<dyn PluginSink>, level: LogLevel) -> Self {
        Self {
            sink,
            level,
            line: Arc::default(),
        }
    }

    fn emit(&self, bytes: &[u8]) {
        let text = String::from_utf8_lossy(bytes);
        let text = text.trim_end_matches(['\r', '\n']);
        if !text.is_empty() {
            self.sink.log(self.level, text);
        }
    }

    /// Emits every full line in `buf` and any 4 KiB chunk; with `all`, the
    /// partial rest too.
    fn drain(&self, buf: &mut Vec<u8>, all: bool) {
        while let Some(end) = buf
            .iter()
            .position(|&b| b == b'\n')
            .map(|i| i + 1)
            .or_else(|| (buf.len() >= limits::MAX_LOG_BYTES).then_some(limits::MAX_LOG_BYTES))
            .or_else(|| (all && !buf.is_empty()).then_some(buf.len()))
        {
            let end = end.min(limits::MAX_LOG_BYTES);
            self.emit(&buf[..end]);
            buf.drain(..end);
        }
    }
}

impl IsTerminal for LogStream {
    fn is_terminal(&self) -> bool {
        false
    }
}

impl StdoutStream for LogStream {
    fn async_stream(&self) -> Box<dyn tokio::io::AsyncWrite + Send + Sync> {
        Box::new(self.clone())
    }
}

impl tokio::io::AsyncWrite for LogStream {
    fn poll_write(
        self: Pin<&mut Self>,
        _cx: &mut Context<'_>,
        data: &[u8],
    ) -> Poll<std::io::Result<usize>> {
        let mut buf = self.line.lock().unwrap_or_else(|e| e.into_inner());
        buf.extend_from_slice(data);
        self.drain(&mut buf, false);
        Poll::Ready(Ok(data.len()))
    }

    fn poll_flush(self: Pin<&mut Self>, _cx: &mut Context<'_>) -> Poll<std::io::Result<()>> {
        let mut buf = self.line.lock().unwrap_or_else(|e| e.into_inner());
        self.drain(&mut buf, true);
        Poll::Ready(Ok(()))
    }

    fn poll_shutdown(self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<std::io::Result<()>> {
        self.poll_flush(cx)
    }
}

impl State {
    fn new(
        sink: Arc<dyn PluginSink>,
        pages: Arc<Mutex<Vec<u64>>>,
        wasi: WasiCtx,
        http_hosts: Vec<String>,
    ) -> Self {
        Self {
            wasi,
            http: WasiHttpCtx::new(),
            http_hooks: crate::http::Hooks { hosts: http_hosts },
            table: ResourceTable::new(),
            sink,
            pages,
            timer_interval_ms: 0,
            limiter: Limiter::new(),
            budget: Budget::new(),
        }
    }
}

impl WasiView for State {
    fn ctx(&mut self) -> WasiCtxView<'_> {
        WasiCtxView {
            ctx: &mut self.wasi,
            table: &mut self.table,
        }
    }
}

impl WasiHttpView for State {
    fn http(&mut self) -> WasiHttpCtxView<'_> {
        WasiHttpCtxView {
            ctx: &mut self.http,
            table: &mut self.table,
            hooks: &mut self.http_hooks,
        }
    }
}

impl bindings::openkneeboard::plugin::host::Host for State {
    fn log(&mut self, level: bindings::openkneeboard::plugin::host::LogLevel, message: String) {
        self.sink.log(LogLevel::from(level), &message);
    }

    fn set_timer_interval(&mut self, ms: u32) {
        self.timer_interval_ms = ms;
    }

    fn now_ms(&mut self) -> u64 {
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .map_or(0, |d| d.as_millis() as u64)
    }
}

impl bindings::openkneeboard::plugin::ui::Host for State {
    fn post_to_page(&mut self, page: u64, message: String) {
        self.sink.post_to_page(page, message);
    }

    fn post_to_all_pages(&mut self, message: String) {
        self.sink.post_to_all_pages(message);
    }

    fn pages(&mut self) -> Vec<u64> {
        self.pages.lock().unwrap_or_else(|e| e.into_inner()).clone()
    }
}

/// The WASI context: empty env, args and stdin; stdout and stderr to the log;
/// `/data` read-write when `data_dir` is given, and nothing else.
fn wasi_ctx(sink: &Arc<dyn PluginSink>, data_dir: Option<&Path>) -> wasmtime::Result<WasiCtx> {
    let mut builder = WasiCtx::builder();
    builder
        .stdout(LogStream::new(sink.clone(), LogLevel::Info))
        .stderr(LogStream::new(sink.clone(), LogLevel::Warn));
    if let Some(dir) = data_dir {
        builder.preopened_dir(dir, "/data", FsPerms::ReadWrite)?;
    }
    Ok(builder.build())
}

/// Links the interfaces every plugin gets: `host`, and the WASI interfaces that
/// Rust's `wasm32-wasip2` std imports (clocks, random, io, cli). The latter
/// carry no data: the context has empty environment, args and stdin.
fn link_always(linker: &mut Linker<State>) -> wasmtime::Result<()> {
    use wasmtime_wasi::cli::WasiCli;
    use wasmtime_wasi::p2::{add_to_linker_proxy_interfaces_sync, bindings::cli};

    add_to_linker_proxy_interfaces_sync(linker)?;
    cli::exit::add_to_linker::<State, WasiCli>(linker, State::cli)?;
    cli::environment::add_to_linker::<State, WasiCli>(linker, State::cli)?;
    cli::terminal_input::add_to_linker::<State, WasiCli>(linker, State::cli)?;
    cli::terminal_output::add_to_linker::<State, WasiCli>(linker, State::cli)?;
    cli::terminal_stdin::add_to_linker::<State, WasiCli>(linker, State::cli)?;
    cli::terminal_stdout::add_to_linker::<State, WasiCli>(linker, State::cli)?;
    cli::terminal_stderr::add_to_linker::<State, WasiCli>(linker, State::cli)?;
    bindings::openkneeboard::plugin::host::add_to_linker::<State, HasSelf<State>>(linker, |s| s)
}

/// Links `wasi:filesystem` (types and preopens). Not `add_to_linker_sync`,
/// which also links sockets.
fn link_filesystem(linker: &mut Linker<State>) -> wasmtime::Result<()> {
    use wasmtime_wasi::filesystem::{WasiFilesystem, WasiFilesystemView as _};
    use wasmtime_wasi::p2::bindings::{filesystem::preopens, sync::filesystem::types};

    types::add_to_linker::<State, WasiFilesystem>(linker, State::filesystem)?;
    preopens::add_to_linker::<State, WasiFilesystem>(linker, State::filesystem)
}

/// Ticks of `EPOCH_TICK` that make up one call's CPU budget.
fn call_budget_ticks() -> u64 {
    (limits::CALL_BUDGET.as_millis() / limits::EPOCH_TICK.as_millis()) as u64
}

/// Wall-clock accounting of one guest call, so that time spent in host
/// imports does not count against `CALL_BUDGET`.
///
/// Wasmtime's call hook marks every guest-to-host transition (all imports:
/// HTTP, filesystem, clocks, `host.log`, ...), and the time spent in host
/// code between `CallingHost` and `ReturningFromHost` is summed (guest code
/// the host calls back into, such as `cabi_realloc`, is not). Epoch deadlines only fire
/// in guest code; when one does, guest time is the call's wall time minus
/// host time, and the deadline moves to the end of the unused budget, or the
/// call traps. Host time is credited up to `MAX_HOST_TIME_PER_CALL` per call,
/// so a guest cannot buy unlimited time with host calls, cheap or slow. A
/// guest spinning in its own code still traps after about `CALL_BUDGET`
/// (within one tick).
struct Budget {
    armed_at: Instant,
    /// Start of the host code now running, if any.
    host_since: Option<Instant>,
    /// Host imports entered and not yet returned (nested through realloc).
    host_depth: u32,
    host_time: Duration,
}

impl Budget {
    fn new() -> Self {
        Self {
            armed_at: Instant::now(),
            host_since: None,
            host_depth: 0,
            host_time: Duration::ZERO,
        }
    }

    /// Credits only time in host code: a host import can call back into the
    /// guest (`cabi_realloc` for returned strings and lists), so the span is
    /// paused while that guest code runs and resumed when it returns.
    fn on_call_hook(&mut self, hook: CallHook) {
        match hook {
            CallHook::CallingHost => {
                self.pause();
                self.host_depth += 1;
                self.host_since = Some(Instant::now());
            }
            CallHook::ReturningFromHost => {
                self.pause();
                self.host_depth = self.host_depth.saturating_sub(1);
            }
            CallHook::CallingWasm => self.pause(),
            // Back in the host import that called the guest, if any.
            CallHook::ReturningFromWasm if self.host_depth > 0 => {
                self.host_since = Some(Instant::now());
            }
            CallHook::ReturningFromWasm => {}
        }
    }

    /// Adds the running host span, if any, to `host_time`.
    fn pause(&mut self) {
        if let Some(since) = self.host_since.take() {
            self.host_time += since.elapsed();
        }
    }

    /// Called when the epoch deadline is reached in guest code.
    fn on_deadline(&self) -> UpdateDeadline {
        let credit = self.host_time.min(limits::MAX_HOST_TIME_PER_CALL);
        let guest = self.armed_at.elapsed().saturating_sub(credit);
        match limits::CALL_BUDGET.checked_sub(guest) {
            Some(left) if !left.is_zero() => {
                let tick = limits::EPOCH_TICK.as_nanos();
                UpdateDeadline::Continue(left.as_nanos().div_ceil(tick) as u64)
            }
            _ => UpdateDeadline::Interrupt,
        }
    }
}

/// The one place the CPU deadline is set: before each guest call (and before
/// instantiation, which runs start functions). Resets the host-time account.
fn arm(store: &mut Store<State>) {
    store.data_mut().budget = Budget::new();
    store.set_epoch_deadline(call_budget_ticks());
}

/// A running plugin component with a memory cap and a per-call CPU budget.
pub struct PluginInstance {
    store: Store<State>,
    plugin: bindings::Plugin,
    /// Set by the first failed call; later calls return it without entering
    /// the guest.
    stopped: Option<StopReason>,
}

impl PluginInstance {
    /// Instantiates `component`, linking the always-on imports, `ui` when
    /// `perms.ui_tab` is set, `wasi:filesystem` when
    /// `perms.storage_plugin_dir` is set (then `data_dir`, which must exist,
    /// is preopened as `/data`) and `wasi:http` when `perms.net_http_hosts`
    /// is set (requests limited to those hosts, see `http::is_allowed`). Host imports go to `sink`; `pages` is what
    /// `ui.pages` returns.
    pub fn new(
        engine: &Engine,
        component: &Component,
        perms: &Permissions,
        data_dir: &Path,
        sink: Arc<dyn PluginSink>,
        pages: Arc<Mutex<Vec<u64>>>,
    ) -> Result<Self, StopReason> {
        let mut linker = Linker::new(engine);
        link_always(&mut linker).map_err(|e| StopReason::Trap(format!("{e:#}")))?;
        if perms.ui_tab {
            bindings::openkneeboard::plugin::ui::add_to_linker::<State, HasSelf<State>>(
                &mut linker,
                |s| s,
            )
            .map_err(|e| StopReason::Trap(format!("{e:#}")))?;
        }
        if perms.storage_plugin_dir {
            link_filesystem(&mut linker).map_err(|e| StopReason::Trap(format!("{e:#}")))?;
        }
        if perms.net_http_hosts.is_some() {
            // `wasi:http/types` and `outgoing-handler` only; no sockets.
            wasmtime_wasi_http::p2::add_only_http_to_linker_sync(&mut linker)
                .map_err(|e| StopReason::Trap(format!("{e:#}")))?;
        }
        let wasi = wasi_ctx(&sink, perms.storage_plugin_dir.then_some(data_dir))
            .map_err(|e| StopReason::Trap(format!("cannot open the data directory: {e:#}")))?;
        let hosts = perms.net_http_hosts.clone().unwrap_or_default();
        let mut store = Store::new(engine, State::new(sink, pages, wasi, hosts));
        store.limiter(|s| &mut s.limiter);
        store.call_hook(|mut s, hook| {
            s.data_mut().budget.on_call_hook(hook);
            Ok(())
        });
        store.epoch_deadline_callback(|s| Ok(s.data().budget.on_deadline()));
        arm(&mut store);
        let result = bindings::Plugin::instantiate(&mut store, component, &linker);
        match result {
            Ok(plugin) => Ok(Self {
                store,
                plugin,
                stopped: None,
            }),
            Err(e) => Err(Self::classify(&store, &e)),
        }
    }

    fn classify(store: &Store<State>, error: &wasmtime::Error) -> StopReason {
        if store.data().limiter.limit_exceeded {
            StopReason::OutOfMemory
        } else if error.downcast_ref::<Trap>() == Some(&Trap::Interrupt) {
            StopReason::CpuBudget
        } else {
            StopReason::Trap(format!("{error:#}"))
        }
    }

    fn call<T>(
        &mut self,
        f: impl FnOnce(&bindings::Plugin, &mut Store<State>) -> wasmtime::Result<T>,
    ) -> Result<T, StopReason> {
        if let Some(reason) = &self.stopped {
            return Err(reason.clone());
        }
        arm(&mut self.store);
        f(&self.plugin, &mut self.store).map_err(|e| {
            let reason = Self::classify(&self.store, &e);
            self.stopped = Some(reason.clone());
            reason
        })
    }

    pub fn call_start(&mut self) -> Result<(), StopReason> {
        self.call(|p, s| p.call_start(s))
    }

    pub fn call_stop(&mut self) -> Result<(), StopReason> {
        self.call(|p, s| p.call_stop(s))
    }

    pub fn call_on_page_message(
        &mut self,
        page: u64,
        message: &str,
    ) -> Result<Result<String, String>, StopReason> {
        self.call(|p, s| p.call_on_page_message(s, page, message))
    }

    pub fn call_on_dcs_event(&mut self, name: &str, payload: &str) -> Result<(), StopReason> {
        self.call(|p, s| p.call_on_dcs_event(s, name, payload))
    }

    pub fn call_on_timer(&mut self) -> Result<(), StopReason> {
        self.call(|p, s| p.call_on_timer(s))
    }

    /// The interval the plugin last requested, in milliseconds (0 is off); the
    /// worker clamps it to the minimum.
    pub fn timer_interval_ms(&self) -> u32 {
        self.store.data().timer_interval_ms
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use wasmtime::{Instance, Module};

    /// Runs `wat`'s exported `run` against a store with the production limiter.
    fn run(wat: &str) -> (Store<State>, wasmtime::Result<()>) {
        let engine = Engine::default();
        let module = Module::new(&engine, wat).unwrap();
        let mut store = Store::new(
            &engine,
            State::new(
                Arc::new(crate::testing::LogSink::default()),
                Arc::default(),
                WasiCtx::builder().build(),
                Vec::new(),
            ),
        );
        store.limiter(|s| &mut s.limiter);
        let result = Instance::new(&mut store, &module, &[])
            .and_then(|i| i.get_typed_func::<(), ()>(&mut store, "run"))
            .and_then(|f| f.call(&mut store, ()));
        (store, result)
    }

    fn budget(wall: Duration, host: Duration) -> Budget {
        Budget {
            armed_at: Instant::now() - wall,
            host_since: None,
            host_depth: 0,
            host_time: host,
        }
    }

    /// Drives `on_call_hook`, sleeping where `None` appears.
    fn host_time_of(steps: &[Option<CallHook>], sleep: Duration) -> Duration {
        let mut b = Budget::new();
        for step in steps {
            match step {
                Some(hook) => b.on_call_hook(*hook),
                None => std::thread::sleep(sleep),
            }
        }
        b.host_time
    }

    #[test]
    fn guest_code_inside_a_host_call_is_not_credited() {
        use CallHook::*;
        // Host import calling the guest's cabi_realloc; the time passes in wasm.
        let t = host_time_of(
            &[
                Some(CallingHost),
                Some(CallingWasm),
                None,
                Some(ReturningFromWasm),
                Some(ReturningFromHost),
            ],
            Duration::from_millis(60),
        );
        assert!(t < Duration::from_millis(30), "credited {t:?}");
    }

    #[test]
    fn nested_host_call_inside_realloc_keeps_the_outer_span() {
        use CallHook::*;
        // host [sleep] -> wasm [sleep] -> host [sleep] -> back out.
        let t = host_time_of(
            &[
                Some(CallingHost),
                None,
                Some(CallingWasm),
                None,
                Some(CallingHost),
                None,
                Some(ReturningFromHost),
                Some(ReturningFromWasm),
                Some(ReturningFromHost),
            ],
            Duration::from_millis(40),
        );
        // Two host sleeps credited (>= 80 ms), the wasm sleep not (< 120 ms).
        assert!(t >= Duration::from_millis(80), "credited {t:?}");
        assert!(t < Duration::from_millis(115), "credited {t:?}");
    }

    #[test]
    fn host_time_is_excluded_from_the_budget_up_to_the_bound() {
        let ms = Duration::from_millis;
        // 50 ms of guest time: the rest of the budget is granted.
        assert!(matches!(
            budget(ms(550), ms(500)).on_deadline(),
            UpdateDeadline::Continue(1..=5)
        ));
        // 100 ms of guest time and no host time: trap.
        assert!(matches!(
            budget(ms(100), ms(0)).on_deadline(),
            UpdateDeadline::Interrupt
        ));
        // Host time past the bound is not credited, however it was spent.
        let wall = limits::MAX_HOST_TIME_PER_CALL + ms(50);
        assert!(matches!(
            budget(wall, wall).on_deadline(),
            UpdateDeadline::Continue(_)
        ));
        let wall = limits::MAX_HOST_TIME_PER_CALL + limits::CALL_BUDGET;
        assert!(matches!(
            budget(wall, wall).on_deadline(),
            UpdateDeadline::Interrupt
        ));
    }

    #[test]
    fn memory_cap_is_total_across_memories() {
        // Two memories, each grown by 40 MiB (640 pages): fine alone, over the
        // 64 MiB cap together.
        let (store, result) = run(r#"(module
            (memory 1) (memory 1)
            (func (export "run")
              (if (i32.eq (memory.grow 0 (i32.const 640)) (i32.const -1)) (then unreachable))
              (if (i32.eq (memory.grow 1 (i32.const 640)) (i32.const -1)) (then unreachable))))"#);
        let error = result.unwrap_err();
        assert_eq!(
            PluginInstance::classify(&store, &error),
            StopReason::OutOfMemory
        );
    }

    #[test]
    fn one_memory_below_the_cap_grows() {
        let (_, result) = run(r#"(module
            (memory 1)
            (func (export "run")
              (if (i32.eq (memory.grow 0 (i32.const 640)) (i32.const -1)) (then unreachable))))"#);
        result.unwrap();
    }

    #[test]
    fn table_growth_past_the_bound_is_out_of_memory() {
        let (store, result) = run(&format!(
            r#"(module
            (table 1 funcref)
            (func (export "run")
              (drop (table.grow 0 (ref.null func) (i32.const {})))))"#,
            limits::MAX_TABLE_ELEMENTS + 1
        ));
        let error = result.unwrap_err();
        assert_eq!(
            PluginInstance::classify(&store, &error),
            StopReason::OutOfMemory
        );
    }
}

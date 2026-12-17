//! One plugin component instance: store, linker, memory cap and CPU budget.

use std::fmt;

use wasmtime::component::{Component, HasSelf, Linker, ResourceTable};
use wasmtime::{Engine, ResourceLimiter, Store, StoreLimits, StoreLimitsBuilder, Trap};
use wasmtime_wasi::cli::WasiCliView;
use wasmtime_wasi::{WasiCtx, WasiCtxView, WasiView};

use crate::bindings::{self, openkneeboard::plugin::host::LogLevel};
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

impl Drop for EpochTicker {
    fn drop(&mut self) {
        drop(self.stop.take());
        if let Some(thread) = self.thread.take() {
            let _ = thread.join();
        }
    }
}

/// `StoreLimits` plus a typed record that a memory grow was refused.
struct Limiter {
    inner: StoreLimits,
    memory_exceeded: bool,
}

impl ResourceLimiter for Limiter {
    fn memory_growing(
        &mut self,
        current: usize,
        desired: usize,
        maximum: Option<usize>,
    ) -> wasmtime::Result<bool> {
        let result = self.inner.memory_growing(current, desired, maximum);
        if !matches!(result, Ok(true)) {
            self.memory_exceeded = true;
        }
        result
    }

    fn table_growing(
        &mut self,
        current: usize,
        desired: usize,
        maximum: Option<usize>,
    ) -> wasmtime::Result<bool> {
        self.inner.table_growing(current, desired, maximum)
    }
}

type LogFn = Box<dyn Fn(LogLevel, &str) + Send>;

/// Per-instance host state.
struct State {
    wasi: WasiCtx,
    table: ResourceTable,
    log: LogFn,
    timer_interval_ms: u32,
    limiter: Limiter,
}

impl WasiView for State {
    fn ctx(&mut self) -> WasiCtxView<'_> {
        WasiCtxView {
            ctx: &mut self.wasi,
            table: &mut self.table,
        }
    }
}

impl bindings::openkneeboard::plugin::host::Host for State {
    fn log(&mut self, level: LogLevel, message: String) {
        (self.log)(level, &message);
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
    fn post_to_page(&mut self, _page: u64, _message: String) {}

    fn post_to_all_pages(&mut self, _message: String) {}

    fn pages(&mut self) -> Vec<u64> {
        Vec::new()
    }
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

/// Ticks of `EPOCH_TICK` that make up one call's CPU budget.
fn call_budget_ticks() -> u64 {
    (limits::CALL_BUDGET.as_millis() / limits::EPOCH_TICK.as_millis()) as u64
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
    /// Instantiates `component`, linking the always-on imports and `ui` when
    /// `perms.ui_tab` is set.
    pub fn new(
        engine: &Engine,
        component: &Component,
        perms: &Permissions,
        log: impl Fn(LogLevel, &str) + Send + 'static,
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
        let mut store = Store::new(
            engine,
            State {
                wasi: WasiCtx::builder().build(),
                table: ResourceTable::new(),
                log: Box::new(log),
                timer_interval_ms: 0,
                limiter: Limiter {
                    inner: StoreLimitsBuilder::new()
                        .memory_size(limits::MEMORY_LIMIT_BYTES)
                        .trap_on_grow_failure(true)
                        .build(),
                    memory_exceeded: false,
                },
            },
        );
        store.limiter(|s| &mut s.limiter);
        // Instantiation runs guest code too (start functions): give it a budget.
        store.set_epoch_deadline(call_budget_ticks());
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

    /// The one place the CPU deadline is set: before each guest call. Host I/O
    /// time must be excluded by extending the deadline around host calls.
    fn arm(&mut self) {
        self.store.set_epoch_deadline(call_budget_ticks());
    }

    fn classify(store: &Store<State>, error: &wasmtime::Error) -> StopReason {
        if store.data().limiter.memory_exceeded {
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
        self.arm();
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

    /// The interval the plugin last requested, in milliseconds (0 is off).
    pub fn timer_interval_ms(&self) -> u32 {
        self.store.data().timer_interval_ms
    }
}

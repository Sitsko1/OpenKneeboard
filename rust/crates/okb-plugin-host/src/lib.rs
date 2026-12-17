//! WebAssembly plugin host: wasmtime engine, the `openkneeboard:plugin@1.0.0`
//! contract, limits and (in later modules) workers, storage and HTTP.
//!
//! x64 only; never linked into injectable or 32-bit code.

pub mod limits;
pub mod validate;

pub use validate::{ValidationError, validate_component};

use wasmtime::component::{HasSelf, Linker, ResourceTable};
use wasmtime::{Config, Engine};
use wasmtime_wasi::cli::WasiCliView;
use wasmtime_wasi::{WasiCtx, WasiCtxView, WasiView};

mod bindings {
    wasmtime::component::bindgen!({
        path: "wit/plugin.wit",
        world: "plugin",
    });
}

use bindings::openkneeboard::plugin::host::LogLevel;

/// What a plugin's manifest was granted.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Permissions {
    /// `ui.tab`: the `ui` import.
    pub ui_tab: bool,
    /// `storage.plugin-dir`: `wasi:filesystem` with one preopen `/data`.
    pub storage_plugin_dir: bool,
    /// `net.http`: exact host names that `wasi:http` may reach.
    pub net_http_hosts: Option<Vec<String>>,
    /// `sim.dcs.read`: `on-dcs-event` is delivered.
    pub sim_dcs_read: bool,
}

/// An engine with the component model and epoch interruption on.
pub fn new_engine() -> wasmtime::Result<Engine> {
    let mut config = Config::new();
    config.wasm_component_model(true);
    config.epoch_interruption(true);
    Engine::new(&config)
}

type LogFn = Box<dyn Fn(LogLevel, &str) + Send>;

/// Per-instance host state.
struct State {
    wasi: WasiCtx,
    table: ResourceTable,
    log: LogFn,
    timer_interval_ms: u32,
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

/// Helpers for tests (this crate's and later tasks').
#[cfg(any(test, feature = "testing"))]
pub mod testing {
    use super::*;
    use std::path::Path;
    use std::sync::{Arc, Mutex};
    use wasmtime::Store;
    use wasmtime::component::Component;

    /// Collects the messages a plugin logs through `host.log`.
    #[derive(Clone, Default)]
    pub struct LogSink(Arc<Mutex<Vec<String>>>);

    impl LogSink {
        pub fn lines(&self) -> Vec<String> {
            self.0.lock().unwrap().clone()
        }
    }

    fn call_budget_ticks() -> u64 {
        (limits::CALL_BUDGET.as_millis() / limits::EPOCH_TICK.as_millis()) as u64
    }

    /// A running plugin component.
    pub struct Instance {
        store: Store<State>,
        plugin: bindings::Plugin,
    }

    /// Instantiates the component at `wasm`, linking the always-on imports and
    /// `ui` when `perms.ui_tab` is set.
    pub fn instantiate(
        engine: &Engine,
        wasm: &Path,
        perms: Permissions,
        sink: LogSink,
    ) -> wasmtime::Result<Instance> {
        let component = Component::from_file(engine, wasm)?;
        let mut linker = Linker::new(engine);
        link_always(&mut linker)?;
        if perms.ui_tab {
            bindings::openkneeboard::plugin::ui::add_to_linker::<State, HasSelf<State>>(
                &mut linker,
                |s| s,
            )?;
        }
        let mut store = Store::new(
            engine,
            State {
                wasi: WasiCtx::builder().build(),
                table: ResourceTable::new(),
                log: Box::new(move |_, message| sink.0.lock().unwrap().push(message.to_string())),
                timer_interval_ms: 0,
            },
        );
        // Instantiation runs guest code too (start functions): give it a budget.
        store.set_epoch_deadline(call_budget_ticks());
        let plugin = bindings::Plugin::instantiate(&mut store, &component, &linker)?;
        Ok(Instance { store, plugin })
    }

    impl Instance {
        fn arm(&mut self) {
            self.store.set_epoch_deadline(call_budget_ticks());
        }

        pub fn start(&mut self) -> wasmtime::Result<()> {
            self.arm();
            self.plugin.call_start(&mut self.store)
        }

        pub fn stop(&mut self) -> wasmtime::Result<()> {
            self.arm();
            self.plugin.call_stop(&mut self.store)
        }

        pub fn on_page_message(
            &mut self,
            page: u64,
            message: &str,
        ) -> wasmtime::Result<Result<String, String>> {
            self.arm();
            self.plugin
                .call_on_page_message(&mut self.store, page, message)
        }

        pub fn on_dcs_event(&mut self, name: &str, payload: &str) -> wasmtime::Result<()> {
            self.arm();
            self.plugin
                .call_on_dcs_event(&mut self.store, name, payload)
        }

        pub fn on_timer(&mut self) -> wasmtime::Result<()> {
            self.arm();
            self.plugin.call_on_timer(&mut self.store)
        }

        /// The interval the plugin last requested, in milliseconds (0 is off).
        pub fn timer_interval_ms(&self) -> u32 {
            self.store.data().timer_interval_ms
        }
    }
}

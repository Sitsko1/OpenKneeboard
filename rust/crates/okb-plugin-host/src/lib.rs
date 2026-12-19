//! WebAssembly plugin host: wasmtime engine, the `openkneeboard:plugin@1.0.0`
//! contract, limits and (in later modules) workers, storage and HTTP.
//!
//! x64 only; never linked into injectable or 32-bit code.

pub mod host;
pub mod http;
pub mod instance;
pub mod limits;
pub mod queue;
pub mod validate;

pub use instance::{EpochTicker, PluginInstance, StopReason};
pub use validate::{ValidationError, validate_component};

use wasmtime::{Config, Engine};

pub(crate) mod bindings {
    wasmtime::component::bindgen!({
        path: "wit/plugin.wit",
        world: "plugin",
    });
}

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

/// Helpers for tests (this crate's and later tasks').
#[cfg(any(test, feature = "testing"))]
pub mod testing {
    use super::*;
    use std::path::Path;
    use std::sync::{Arc, Mutex};
    use wasmtime::component::Component;

    /// Collects the messages a plugin logs through `host.log`.
    #[derive(Clone, Default)]
    pub struct LogSink(Arc<Mutex<Vec<String>>>);

    impl LogSink {
        pub fn lines(&self) -> Vec<String> {
            self.0.lock().unwrap().clone()
        }
    }

    impl crate::host::PluginSink for LogSink {
        fn post_to_page(&self, _page: u64, _message: String) {}
        fn post_to_all_pages(&self, _message: String) {}
        fn page_reply(&self, _request: u64, _result: Result<String, String>) {}
        fn stopped(&self, _reason: &StopReason) {}
        fn log(&self, _level: crate::host::LogLevel, message: &str) {
            self.0.lock().unwrap().push(message.to_string());
        }
    }

    /// A running plugin component; the production type.
    pub type Instance = PluginInstance;

    /// Instantiates the component at `wasm`, linking the always-on imports and
    /// `ui` when `perms.ui_tab` is set.
    pub fn instantiate(
        engine: &Engine,
        wasm: &Path,
        perms: Permissions,
        sink: LogSink,
    ) -> Result<Instance, StopReason> {
        let component =
            Component::from_file(engine, wasm).map_err(|e| StopReason::Trap(format!("{e:#}")))?;
        PluginInstance::new(
            engine,
            &component,
            &perms,
            Path::new(""),
            Arc::new(sink),
            Arc::default(),
        )
    }
}

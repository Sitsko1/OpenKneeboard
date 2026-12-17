//! Install-time validation: a component may import only what its manifest
//! declared, so undeclared capabilities are never linked.

use std::fmt;

use wasmtime::Engine;
use wasmtime::component::Component;

use crate::Permissions;

/// The permission that gates an import.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Gate {
    /// No permission needed.
    Always,
    /// `"UITab"`.
    UiTab,
    /// `"StoragePluginDir"`.
    StoragePluginDir,
    /// `"NetHttp"`.
    NetHttp,
}

impl Gate {
    /// The manifest permission name; `None` for [`Gate::Always`].
    pub fn permission(self) -> Option<&'static str> {
        match self {
            Gate::Always => None,
            Gate::UiTab => Some("UITab"),
            Gate::StoragePluginDir => Some("StoragePluginDir"),
            Gate::NetHttp => Some("NetHttp"),
        }
    }

    fn granted(self, perms: &Permissions) -> bool {
        match self {
            Gate::Always => true,
            Gate::UiTab => perms.ui_tab,
            Gate::StoragePluginDir => perms.storage_plugin_dir,
            Gate::NetHttp => perms.net_http_hosts.is_some(),
        }
    }
}

/// Import name prefixes (version suffix removed) and what gates them. Anything
/// not listed, including all of `wasi:sockets`, is refused as unknown.
/// The always-on entries are the WASI interfaces that `wasm32-wasip2` Rust std
/// imports; the host links them with empty environment, args and stdin.
pub const IMPORT_GATES: &[(&str, Gate)] = &[
    ("openkneeboard:plugin/host", Gate::Always),
    ("openkneeboard:plugin/ui", Gate::UiTab),
    ("wasi:io/", Gate::Always),
    ("wasi:clocks/", Gate::Always),
    ("wasi:random/", Gate::Always),
    ("wasi:cli/stdin", Gate::Always),
    ("wasi:cli/stdout", Gate::Always),
    ("wasi:cli/stderr", Gate::Always),
    ("wasi:cli/environment", Gate::Always),
    ("wasi:cli/exit", Gate::Always),
    ("wasi:cli/terminal-", Gate::Always),
    ("wasi:filesystem/", Gate::StoragePluginDir),
    ("wasi:http/", Gate::NetHttp),
];

/// The gate for an import name such as `wasi:http/types@0.2.4`, if known.
pub fn gate_for(import: &str) -> Option<Gate> {
    let name = import.split('@').next().unwrap_or(import);
    IMPORT_GATES
        .iter()
        .find(|(prefix, _)| name.starts_with(prefix))
        .map(|&(_, gate)| gate)
}

/// Exports the contract requires.
const REQUIRED_EXPORTS: &[&str] = &[
    "start",
    "stop",
    "on-page-message",
    "on-dcs-event",
    "on-timer",
];

/// Why a component was refused.
#[derive(Debug, PartialEq, Eq)]
pub enum ValidationError {
    /// Not a valid component (for example a core module).
    NotAComponent(String),
    /// Imports an interface whose permission was not declared.
    UndeclaredImport {
        interface: String,
        permission: &'static str,
    },
    /// Imports something outside the contract.
    UnknownImport(String),
    /// A required export is absent.
    MissingExport(String),
}

impl fmt::Display for ValidationError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::NotAComponent(e) => write!(f, "not a WebAssembly component: {e}"),
            Self::UndeclaredImport {
                interface,
                permission,
            } => write!(
                f,
                "imports {interface}, which needs permission {permission}"
            ),
            Self::UnknownImport(name) => write!(f, "imports {name}, which is not allowed"),
            Self::MissingExport(name) => write!(f, "missing required export {name}"),
        }
    }
}

impl std::error::Error for ValidationError {}

/// Checks that `wasm` is a component whose imports are all allowed by `perms`
/// and that it exports the contract. It is not instantiated.
pub fn validate_component(
    engine: &Engine,
    wasm: &[u8],
    perms: &Permissions,
) -> Result<(), ValidationError> {
    let component = Component::new(engine, wasm)
        .map_err(|e| ValidationError::NotAComponent(format!("{e:#}")))?;
    let ty = component.component_type();
    for (name, _) in ty.imports(engine) {
        let gate =
            gate_for(name).ok_or_else(|| ValidationError::UnknownImport(name.to_string()))?;
        if !gate.granted(perms) {
            return Err(ValidationError::UndeclaredImport {
                interface: name.to_string(),
                permission: gate.permission().unwrap_or_default(),
            });
        }
    }
    for required in REQUIRED_EXPORTS {
        if ty.get_export(engine, required).is_none() {
            return Err(ValidationError::MissingExport((*required).to_string()));
        }
    }
    Ok(())
}

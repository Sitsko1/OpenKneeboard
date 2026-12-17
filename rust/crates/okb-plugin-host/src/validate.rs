//! Install-time validation: a component may import only what its manifest
//! declared, so undeclared capabilities are never linked.

use std::fmt;

use wasmtime::Engine;
use wasmtime::component::{
    Component,
    types::{ComponentExtern, ComponentItem},
};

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

/// Imports and what gates them, as (package, interface, gate); an interface of
/// `None` covers the whole package. Packages and interfaces are compared
/// exactly. Anything not listed, including all of `wasi:sockets`, is refused as
/// unknown. The always-on entries are the WASI interfaces that `wasm32-wasip2`
/// Rust std imports; the host links them with empty environment, args and stdin.
pub const IMPORT_GATES: &[(&str, Option<&str>, Gate)] = &[
    ("openkneeboard:plugin", Some("host"), Gate::Always),
    ("openkneeboard:plugin", Some("ui"), Gate::UiTab),
    ("wasi:io", None, Gate::Always),
    ("wasi:clocks", None, Gate::Always),
    ("wasi:random", None, Gate::Always),
    ("wasi:cli", Some("stdin"), Gate::Always),
    ("wasi:cli", Some("stdout"), Gate::Always),
    ("wasi:cli", Some("stderr"), Gate::Always),
    ("wasi:cli", Some("environment"), Gate::Always),
    ("wasi:cli", Some("exit"), Gate::Always),
    ("wasi:cli", Some("terminal-input"), Gate::Always),
    ("wasi:cli", Some("terminal-output"), Gate::Always),
    ("wasi:cli", Some("terminal-stdin"), Gate::Always),
    ("wasi:cli", Some("terminal-stdout"), Gate::Always),
    ("wasi:cli", Some("terminal-stderr"), Gate::Always),
    ("wasi:filesystem", None, Gate::StoragePluginDir),
    ("wasi:http", None, Gate::NetHttp),
];

/// The gate for an import name such as `wasi:http/types@0.2.4`, if known. The
/// contract's own interfaces must be major version 1.
pub fn gate_for(import: &str) -> Option<Gate> {
    let (name, version) = match import.split_once('@') {
        Some((n, v)) => (n, Some(v)),
        None => (import, None),
    };
    let (package, interface) = name.split_once('/')?;
    if interface.is_empty() || interface.contains('/') {
        return None;
    }
    if package == "openkneeboard:plugin"
        && version.is_some_and(|v| v.split('.').next() != Some("1"))
    {
        return None;
    }
    IMPORT_GATES
        .iter()
        .find(|(p, i, _)| *p == package && i.is_none_or(|i| i == interface))
        .map(|&(_, _, gate)| gate)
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
/// and that it exports the contract's functions. Binary components only. It is not instantiated.
pub fn validate_component(
    engine: &Engine,
    wasm: &[u8],
    perms: &Permissions,
) -> Result<(), ValidationError> {
    let component = Component::from_binary(engine, wasm)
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
    // Signatures are enforced when the plugin is instantiated: the bindgen
    // `Plugin::instantiate` typechecks each export against the world.
    for required in REQUIRED_EXPORTS {
        if !matches!(
            ty.get_export(engine, required),
            Some(ComponentExtern {
                ty: ComponentItem::ComponentFunc(_),
                ..
            })
        ) {
            return Err(ValidationError::MissingExport((*required).to_string()));
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn gate_for_is_exact() {
        use Gate::*;
        let cases: &[(&str, Option<Gate>)] = &[
            ("openkneeboard:plugin/host@1.0.0", Some(Always)),
            ("openkneeboard:plugin/host", Some(Always)),
            ("openkneeboard:plugin/ui@1.0.0", Some(UiTab)),
            ("openkneeboard:plugin/ui@1.2.0", Some(UiTab)),
            ("openkneeboard:plugin/ui@2.0.0", None),
            ("openkneeboard:plugin/hostile", None),
            ("openkneeboard:plugin/host-evil", None),
            ("openkneeboard:plugin/UI", None),
            ("other:plugin/ui", None),
            ("wasi:cli/stdin@0.2.4", Some(Always)),
            ("wasi:cli/stdinX", None),
            ("wasi:cli/environmentX", None),
            ("wasi:cli/exitX", None),
            ("wasi:cli/terminal-stdout@0.2.4", Some(Always)),
            ("wasi:cli/terminal-evil", None),
            ("wasi:cli/run@0.2.4", None),
            ("wasi:io/streams@0.2.4", Some(Always)),
            ("wasi:iox/streams", None),
            ("wasi:clocks/monotonic-clock@0.2.4", Some(Always)),
            ("wasi:random/random@0.2.4", Some(Always)),
            ("wasi:filesystem/types@0.2.4", Some(StoragePluginDir)),
            ("wasi:filesystem/preopens@0.2.4", Some(StoragePluginDir)),
            ("wasi:http/outgoing-handler@0.2.4", Some(NetHttp)),
            ("wasi:http/types@0.2.4", Some(NetHttp)),
            ("wasi:http-evil/x", None),
            ("wasi:sockets/tcp@0.2.0", None),
            ("wasi:io", None),
            ("wasi:io/", None),
            ("bare-function", None),
        ];
        for (name, want) in cases {
            assert_eq!(gate_for(name), *want, "{name}");
        }
    }
}

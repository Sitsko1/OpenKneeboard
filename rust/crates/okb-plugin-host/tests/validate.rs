mod common;

use okb_plugin_host::{Permissions, ValidationError, new_engine, validate_component};

fn check(wasm: &[u8], perms: &Permissions) -> Result<(), ValidationError> {
    validate_component(&new_engine().unwrap(), wasm, perms)
}

fn guest_bytes(name: &str) -> Vec<u8> {
    std::fs::read(common::guest(name)).unwrap()
}

fn ui() -> Permissions {
    Permissions {
        ui_tab: true,
        ..Default::default()
    }
}

fn undeclared(r: Result<(), ValidationError>) -> &'static str {
    match r {
        Err(ValidationError::UndeclaredImport { permission, .. }) => permission,
        other => panic!("expected UndeclaredImport, got {other:?}"),
    }
}

#[test]
fn validation_accepts_minimal_with_ui_tab() {
    check(&guest_bytes("minimal"), &ui()).unwrap();
}

#[test]
fn validation_refuses_ui_without_ui_tab() {
    let r = check(&guest_bytes("minimal"), &Permissions::default());
    assert_eq!(undeclared(r), "UITab");
}

#[test]
fn validation_accepts_no_ui_without_permissions() {
    check(&guest_bytes("no_ui"), &Permissions::default()).unwrap();
}

#[test]
fn validation_refuses_undeclared_http() {
    let perms = Permissions {
        storage_plugin_dir: true,
        ..ui()
    };
    assert_eq!(undeclared(check(&guest_bytes("full"), &perms)), "NetHttp");
}

#[test]
fn validation_refuses_undeclared_storage() {
    let perms = Permissions {
        net_http_hosts: Some(vec!["localhost".into()]),
        ..ui()
    };
    assert_eq!(
        undeclared(check(&guest_bytes("full"), &perms)),
        "StoragePluginDir"
    );
}

#[test]
fn validation_accepts_full_with_all() {
    let perms = Permissions {
        storage_plugin_dir: true,
        net_http_hosts: Some(vec!["localhost".into()]),
        ..ui()
    };
    check(&guest_bytes("full"), &perms).unwrap();
}

fn wat_bytes(text: &str) -> Vec<u8> {
    wat::parse_str(text).unwrap()
}

#[test]
fn validation_refuses_unknown_interface() {
    let text = std::fs::read_to_string(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/tests/data/unknown-import.wat"
    ))
    .unwrap();
    match check(&wat_bytes(&text), &ui()) {
        Err(ValidationError::UnknownImport(name)) => assert_eq!(name, "example:other/thing"),
        other => panic!("expected UnknownImport, got {other:?}"),
    }
}

#[test]
fn validation_refuses_non_interface_imports() {
    for text in [
        "(component (import \"f\" (func)))",
        "(component (import \"t\" (type (sub resource))))",
    ] {
        assert!(
            matches!(
                check(&wat_bytes(text), &ui()),
                Err(ValidationError::UnknownImport(_))
            ),
            "{text}"
        );
    }
}

#[test]
fn validation_refuses_core_module() {
    let module = b"\0asm\x01\0\0\0";
    assert!(matches!(
        check(module, &ui()),
        Err(ValidationError::NotAComponent(_))
    ));
}

#[test]
fn validation_refuses_wat_text() {
    assert!(matches!(
        check(b"(component)", &Permissions::default()),
        Err(ValidationError::NotAComponent(_))
    ));
}

const FUNCS: [&str; 5] = [
    "start",
    "stop",
    "on-page-message",
    "on-dcs-event",
    "on-timer",
];

/// A component exporting `FUNCS` (as empty functions) except `skip`; `start` is
/// exported as an instance instead when `start_as_instance`.
fn component_with(skip: Option<&str>, start_as_instance: bool) -> Vec<u8> {
    let mut text = String::from(
        "(component\n (core module $m (func (export \"f\")))\n (core instance $i (instantiate $m))\n (func $f (canon lift (core func $i \"f\")))\n",
    );
    for name in FUNCS {
        if Some(name) == skip {
            continue;
        }
        if name == "start" && start_as_instance {
            text.push_str(" (instance $inst (export \"x\" (func $f)))\n (export \"start\" (instance $inst))\n");
        } else {
            text.push_str(&format!(" (export \"{name}\" (func $f))\n"));
        }
    }
    text.push(')');
    wat_bytes(&text)
}

#[test]
fn validation_refuses_each_missing_export() {
    for name in FUNCS {
        match check(&component_with(Some(name), false), &Permissions::default()) {
            Err(ValidationError::MissingExport(n)) => assert_eq!(n, name),
            other => panic!("{name}: expected MissingExport, got {other:?}"),
        }
    }
}

#[test]
fn validation_refuses_export_that_is_not_a_function() {
    match check(&component_with(None, true), &Permissions::default()) {
        Err(ValidationError::MissingExport(n)) => assert_eq!(n, "start"),
        other => panic!("expected MissingExport(start), got {other:?}"),
    }
}

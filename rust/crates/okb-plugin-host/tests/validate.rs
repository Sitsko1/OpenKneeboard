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

#[test]
fn validation_refuses_unknown_interface() {
    let wat = std::fs::read(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/tests/data/unknown-import.wat"
    ))
    .unwrap();
    match check(&wat, &ui()) {
        Err(ValidationError::UnknownImport(name)) => assert_eq!(name, "example:other/thing"),
        other => panic!("expected UnknownImport, got {other:?}"),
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
fn validation_refuses_missing_export() {
    let wat = b"(component)";
    assert!(matches!(
        check(wat, &Permissions::default()),
        Err(ValidationError::MissingExport(_))
    ));
}

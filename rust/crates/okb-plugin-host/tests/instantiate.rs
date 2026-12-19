mod common;

use okb_plugin_host::testing::{LogSink, instantiate};
use okb_plugin_host::{Permissions, new_engine};

#[test]
fn minimal_guest_starts_and_echoes() {
    let sink = LogSink::default();
    let mut instance = instantiate(
        &new_engine().unwrap(),
        &common::guest("minimal"),
        Permissions {
            ui_tab: true,
            ..Default::default()
        },
        sink.clone(),
    )
    .unwrap();

    instance.call_start().unwrap();
    let reply = instance.call_on_page_message(1, "echo:hi").unwrap();

    assert_eq!(reply, Ok("hi".to_string()));
    assert!(sink.lines().contains(&"start".to_string()));
}

#[test]
fn minimal_without_ui_tab_fails_to_instantiate() {
    let result = instantiate(
        &new_engine().unwrap(),
        &common::guest("minimal"),
        Permissions::default(),
        LogSink::default(),
    );

    assert!(result.is_err());
}

#[test]
fn no_ui_guest_instantiates_without_ui_tab() {
    let mut instance = instantiate(
        &new_engine().unwrap(),
        &common::guest("no_ui"),
        Permissions::default(),
        LogSink::default(),
    )
    .unwrap();

    instance.call_start().unwrap();

    assert_eq!(
        instance.call_on_page_message(1, "echo:x").unwrap(),
        Ok("x".to_string())
    );
}

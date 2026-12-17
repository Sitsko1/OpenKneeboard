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

    instance.start().unwrap();
    let reply = instance.on_page_message(1, "echo:hi").unwrap();

    assert_eq!(reply, Ok("hi".to_string()));
    assert!(sink.lines().contains(&"start".to_string()));
}

//! Test guest for okb-plugin-host. Behavior is driven by the page message.

use std::cell::{Cell, RefCell};

wit_bindgen::generate!({
    path: "../../crates/okb-plugin-host/wit",
    world: "plugin",
});

use openkneeboard::plugin::host::{self, LogLevel};
use openkneeboard::plugin::ui;

thread_local! {
    static TIMER_COUNT: Cell<u32> = const { Cell::new(0) };
    static DCS_COUNT: Cell<u32> = const { Cell::new(0) };
    static HOARD: RefCell<Vec<Vec<u8>>> = const { RefCell::new(Vec::new()) };
}

struct Minimal;

impl Guest for Minimal {
    fn start() {
        host::log(LogLevel::Info, "start");
    }

    fn stop() {
        host::log(LogLevel::Info, "stop");
    }

    fn on_page_message(_page: u64, message: String) -> Result<String, String> {
        if let Some(x) = message.strip_prefix("echo:") {
            return Ok(x.to_string());
        }
        if let Some(ms) = message.strip_prefix("timer:") {
            host::set_timer_interval(ms.parse().map_err(|e| format!("bad interval: {e}"))?);
            return Ok(String::new());
        }
        if let Some(x) = message.strip_prefix("post:") {
            ui::post_to_all_pages(x);
            return Ok(String::new());
        }
        match message.as_str() {
            "spin" => loop {
                std::hint::spin_loop();
            },
            "alloc" => loop {
                // Touch the block so it is really committed and kept alive.
                HOARD.with_borrow_mut(|h| h.push(vec![1u8; 1024 * 1024]));
            },
            "panic" => panic!("requested panic"),
            "count" => Ok(format!(
                r#"{{"timer":{},"dcs":{}}}"#,
                TIMER_COUNT.get(),
                DCS_COUNT.get()
            )),
            // "sleep-host" is reserved for the host-I/O budget test.
            other => Err(format!("unknown message: {other}")),
        }
    }

    fn on_dcs_event(_name: String, _payload: String) {
        DCS_COUNT.set(DCS_COUNT.get() + 1);
    }

    fn on_timer() {
        TIMER_COUNT.set(TIMER_COUNT.get() + 1);
    }
}

export!(Minimal);

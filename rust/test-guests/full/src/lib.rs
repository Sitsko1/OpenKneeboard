//! Test guest for okb-plugin-host: `minimal` plus filesystem and HTTP use.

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

struct Full;

impl Guest for Full {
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
        if let Some(rest) = message.strip_prefix("write:") {
            let (name, text) = rest.split_once(':').ok_or("expected write:<name>:<text>")?;
            return std::fs::write(format!("/data/{name}"), text)
                .map(|()| String::new())
                .map_err(|e| e.to_string());
        }
        if let Some(name) = message.strip_prefix("read:") {
            return std::fs::read_to_string(format!("/data/{name}")).map_err(|e| e.to_string());
        }
        if let Some(url) = message.strip_prefix("fetch:") {
            return fetch(url);
        }
        match message.as_str() {
            "escape" => {
                let ok: Vec<&str> = ["../outside.txt", "/outside.txt", "C:\\outside.txt"]
                    .into_iter()
                    .filter(|p| std::fs::write(p, "x").is_ok())
                    .collect();
                Ok(format!("{ok:?}"))
            }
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

export!(Full);

/// GETs `url` through `wasi:http`; returns "<status> <body length>".
fn fetch(url: &str) -> Result<String, String> {
    use wasi::http::outgoing_handler;
    use wasi::http::types::{Fields, Method, OutgoingRequest, Scheme};

    let (scheme, rest) = url.split_once("://").ok_or("bad url")?;
    let (authority, path) = rest.split_once('/').map_or((rest, "/".to_string()), |(a, p)| {
        (a, format!("/{p}"))
    });
    let request = OutgoingRequest::new(Fields::new());
    request.set_method(&Method::Get).map_err(|()| "method")?;
    request
        .set_scheme(Some(&match scheme {
            "http" => Scheme::Http,
            "https" => Scheme::Https,
            other => Scheme::Other(other.to_string()),
        }))
        .map_err(|()| "scheme")?;
    request.set_authority(Some(authority)).map_err(|()| "authority")?;
    request.set_path_with_query(Some(&path)).map_err(|()| "path")?;
    let future = outgoing_handler::handle(request, None).map_err(|e| format!("{e:?}"))?;
    future.subscribe().block();
    let response = future
        .get()
        .ok_or("no response")?
        .map_err(|()| "response taken")?
        .map_err(|e| format!("{e:?}"))?;
    let status = response.status();
    let body = response.consume().map_err(|()| "consume")?;
    let stream = body.stream().map_err(|()| "stream")?;
    let mut len = 0usize;
    loop {
        match stream.blocking_read(65536) {
            Ok(chunk) => len += chunk.len(),
            Err(wasi::io::streams::StreamError::Closed) => break,
            Err(wasi::io::streams::StreamError::LastOperationFailed(e)) => {
                let code = wasi::http::types::http_error_code(&e);
                return Err(format!("body failed after {len} bytes: {code:?}"));
            }
        }
    }
    Ok(format!("{status} {len}"))
}

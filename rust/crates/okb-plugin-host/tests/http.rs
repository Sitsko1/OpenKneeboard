//! `net.http` through the `full` guest against a local HTTP/1.1 server. No test
//! touches the internet.

mod common;

use okb_plugin_host::host::{Host, LogLevel, PluginHandle, PluginSink, PluginSpec};
use okb_plugin_host::{Permissions, StopReason};
use std::collections::HashMap;
use std::io::{Read, Write};
use std::net::TcpListener;
use std::path::PathBuf;
use std::sync::{Arc, Condvar, Mutex};
use std::thread::JoinHandle;
use std::time::Duration;

#[derive(Default)]
struct State {
    replies: HashMap<u64, Result<String, String>>,
    stopped: Option<StopReason>,
}

#[derive(Default)]
struct Sink {
    state: Mutex<State>,
    changed: Condvar,
}

impl Sink {
    fn reply(&self, request: u64) -> Result<String, String> {
        let mut state = self.state.lock().unwrap();
        loop {
            if let Some(r) = state.replies.get(&request) {
                return r.clone();
            }
            let (s, timeout) = self
                .changed
                .wait_timeout(state, Duration::from_secs(15))
                .unwrap();
            assert!(!timeout.timed_out(), "no reply to request {request}");
            state = s;
        }
    }
}

impl PluginSink for Sink {
    fn post_to_page(&self, _: u64, _: String) {}
    fn post_to_all_pages(&self, _: String) {}
    fn page_reply(&self, request: u64, result: Result<String, String>) {
        self.state.lock().unwrap().replies.insert(request, result);
        self.changed.notify_all();
    }
    fn stopped(&self, reason: &StopReason) {
        self.state.lock().unwrap().stopped = Some(reason.clone());
    }
    fn log(&self, _: LogLevel, _: &str) {}
}

/// A data directory for the `full` guest (it imports `wasi:filesystem`).
struct Scratch(PathBuf);

impl Scratch {
    fn new(name: &str) -> Self {
        let dir = std::env::temp_dir().join(format!("okb-http-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        Self(dir)
    }
}

impl Drop for Scratch {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

fn start(host: &Host, scratch: &Scratch, hosts: &[&str]) -> (PluginHandle, Arc<Sink>) {
    let sink = Arc::new(Sink::default());
    let spec = PluginSpec {
        id: "full".into(),
        wasm_path: common::guest("full"),
        data_dir: scratch.0.clone(),
        permissions: Permissions {
            ui_tab: true,
            storage_plugin_dir: true,
            net_http_hosts: Some(hosts.iter().map(|h| h.to_string()).collect()),
            ..Default::default()
        },
    };
    let handle = host.start(spec, sink.clone()).unwrap();
    (handle, sink)
}

fn call(handle: &PluginHandle, sink: &Sink, request: u64, message: &str) -> Result<String, String> {
    handle.page_message(1, request, message.into()).unwrap();
    sink.reply(request)
}

/// Serves one HTTP/1.1 request on `listener`: waits `delay`, then answers 200
/// with `body_len` bytes. Write errors are ignored (the client may hang up).
fn serve_once(listener: TcpListener, delay: Duration, body_len: usize) -> JoinHandle<()> {
    std::thread::spawn(move || {
        let (mut stream, _) = listener.accept().unwrap();
        let mut request = Vec::new();
        let mut buf = [0u8; 1024];
        while !request.windows(4).any(|w| w == b"\r\n\r\n") {
            match stream.read(&mut buf) {
                Ok(0) | Err(_) => return,
                Ok(n) => request.extend_from_slice(&buf[..n]),
            }
        }
        std::thread::sleep(delay);
        let head =
            format!("HTTP/1.1 200 OK\r\nContent-Length: {body_len}\r\nConnection: close\r\n\r\n");
        if stream.write_all(head.as_bytes()).is_err() {
            return;
        }
        let chunk = vec![b'x'; 64 * 1024];
        let mut left = body_len;
        while left > 0 {
            let n = left.min(chunk.len());
            if stream.write_all(&chunk[..n]).is_err() {
                return;
            }
            left -= n;
        }
    })
}

fn local_listener() -> (TcpListener, u16) {
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let port = listener.local_addr().unwrap().port();
    (listener, port)
}

#[test]
fn fetch_localhost_allowed() {
    let scratch = Scratch::new("allowed");
    let (listener, port) = local_listener();
    let server = serve_once(listener, Duration::ZERO, 10);
    let host = Host::new().unwrap();
    let (handle, sink) = start(&host, &scratch, &["127.0.0.1"]);
    let reply = call(
        &handle,
        &sink,
        1,
        &format!("fetch:http://127.0.0.1:{port}/"),
    );
    handle.stop();
    // Assert first: a failed fetch leaves the server in `accept`.
    assert_eq!(reply, Ok("200 10".into()));
    server.join().unwrap();
}

#[test]
fn fetch_unlisted_refused() {
    let scratch = Scratch::new("unlisted");
    // Bound but never accepted: a refused request never connects.
    let (_listener, port) = local_listener();
    let host = Host::new().unwrap();
    let (handle, sink) = start(&host, &scratch, &["localhost"]);
    let reply = call(
        &handle,
        &sink,
        1,
        &format!("fetch:http://127.0.0.1:{port}/"),
    );
    handle.stop();
    let error = reply.unwrap_err();
    assert!(error.contains("HttpRequestDenied"), "{error}");
}

#[test]
fn response_cap_enforced() {
    let scratch = Scratch::new("cap");
    let (listener, port) = local_listener();
    let server = serve_once(listener, Duration::ZERO, 9 * 1024 * 1024);
    let host = Host::new().unwrap();
    let (handle, sink) = start(&host, &scratch, &["127.0.0.1"]);
    let reply = call(
        &handle,
        &sink,
        1,
        &format!("fetch:http://127.0.0.1:{port}/"),
    );
    handle.stop();
    // The guest gets at most the cap, then the body-size error (not, say, a
    // reset connection).
    let error = reply.unwrap_err();
    let received: usize = error
        .strip_prefix("body failed after ")
        .and_then(|rest| rest.split(' ').next())
        .and_then(|n| n.parse().ok())
        .unwrap_or_else(|| panic!("unexpected error: {error}"));
    assert!(
        received <= okb_plugin_host::limits::HTTP_MAX_RESPONSE_BYTES,
        "{error}"
    );
    assert!(error.contains("HttpResponseBodySize"), "{error}");
    server.join().unwrap();
}

#[test]
fn slow_http_not_counted_against_budget() {
    let scratch = Scratch::new("slow");
    let (listener, port) = local_listener();
    let server = serve_once(listener, Duration::from_millis(500), 10);
    let host = Host::new().unwrap();
    let (handle, sink) = start(&host, &scratch, &["127.0.0.1"]);
    let reply = call(
        &handle,
        &sink,
        1,
        &format!("fetch:http://127.0.0.1:{port}/"),
    );
    let after = call(&handle, &sink, 2, "echo:alive");
    let stopped = sink.state.lock().unwrap().stopped.clone();
    handle.stop();
    assert_eq!(reply, Ok("200 10".into()));
    assert_eq!(after, Ok("alive".into()));
    assert_eq!(stopped, None);
    server.join().unwrap();
}

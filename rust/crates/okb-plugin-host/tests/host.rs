mod common;

use okb_plugin_host::host::{
    Host, LogLevel, PageRejected, PluginHandle, PluginSink, PluginSpec, StartError,
};
use okb_plugin_host::{Permissions, StopReason};
use std::collections::HashMap;
use std::sync::{Arc, Condvar, Mutex};
use std::time::{Duration, Instant};

#[derive(Default)]
struct Recorded {
    replies: HashMap<u64, Result<String, String>>,
    stopped: Vec<StopReason>,
    posts: Vec<String>,
    logs: Vec<String>,
    /// Every page_reply, in order (replies above keeps only the last).
    reply_log: Vec<u64>,
    /// Every sink call by name, in order.
    order: Vec<&'static str>,
}

#[derive(Default)]
struct TestSink {
    state: Mutex<Recorded>,
    panic_on_post: bool,
    /// `log("stop")` sleeps this long (recorded as log_begin/log_end).
    slow_stop_log: Duration,
    changed: Condvar,
}

impl TestSink {
    /// Waits until `f` returns `Some`, or panics after `timeout`.
    fn wait<T>(&self, timeout: Duration, f: impl Fn(&Recorded) -> Option<T>) -> T {
        let deadline = Instant::now() + timeout;
        let mut state = self.state.lock().unwrap();
        loop {
            if let Some(value) = f(&state) {
                return value;
            }
            let left = deadline
                .checked_duration_since(Instant::now())
                .expect("timed out waiting for the sink");
            state = self.changed.wait_timeout(state, left).unwrap().0;
        }
    }

    fn reply(&self, request: u64) -> Result<String, String> {
        self.wait(Duration::from_secs(5), |s| s.replies.get(&request).cloned())
    }
}

impl PluginSink for TestSink {
    fn post_to_page(&self, _page: u64, _message: String) {
        self.state.lock().unwrap().order.push("post_to_page");
    }
    fn post_to_all_pages(&self, message: String) {
        assert!(!self.panic_on_post, "sink panic requested");
        self.state.lock().unwrap().order.push("post_to_all_pages");
        self.state.lock().unwrap().posts.push(message);
        self.changed.notify_all();
    }
    fn page_reply(&self, request: u64, result: Result<String, String>) {
        let mut state = self.state.lock().unwrap();
        state.order.push("page_reply");
        state.reply_log.push(request);
        state.replies.insert(request, result);
        drop(state);
        self.changed.notify_all();
    }
    fn stopped(&self, reason: &StopReason) {
        let mut state = self.state.lock().unwrap();
        state.order.push("stopped");
        state.stopped.push(reason.clone());
        drop(state);
        self.changed.notify_all();
    }
    fn log(&self, _level: LogLevel, message: &str) {
        let slow = message == "stop" && !self.slow_stop_log.is_zero();
        {
            let mut state = self.state.lock().unwrap();
            state.order.push(if slow { "log_begin" } else { "log" });
            state.logs.push(message.to_string());
        }
        if slow {
            std::thread::sleep(self.slow_stop_log);
            self.state.lock().unwrap().order.push("log_end");
        }
        self.changed.notify_all();
    }
}

fn spec(guest: &str, permissions: Permissions) -> PluginSpec {
    PluginSpec {
        id: guest.to_string(),
        wasm_path: common::guest(guest),
        data_dir: std::env::temp_dir(),
        permissions,
    }
}

fn dcs_perms() -> Permissions {
    Permissions {
        ui_tab: true,
        sim_dcs_read: true,
        ..Default::default()
    }
}

fn start(host: &Host, permissions: Permissions) -> (PluginHandle, Arc<TestSink>) {
    let sink = Arc::new(TestSink::default());
    let handle = host
        .start(spec("minimal", permissions), sink.clone())
        .unwrap();
    (handle, sink)
}

#[test]
fn events_delivered_in_order() {
    let host = Host::new().unwrap();
    let (plugin, sink) = start(&host, dcs_perms());
    for i in 0..50 {
        plugin.dcs_event("Other".into(), format!("{i}"));
    }
    plugin.page_message(1, 1, "count".into()).unwrap();
    assert_eq!(sink.reply(1), Ok(r#"{"timer":0,"dcs":50}"#.to_string()));
}

#[test]
fn dcs_events_need_permission() {
    let host = Host::new().unwrap();
    let (plugin, sink) = start(
        &host,
        Permissions {
            ui_tab: true,
            ..Default::default()
        },
    );
    for _ in 0..5 {
        plugin.dcs_event("Other".into(), "{}".into());
    }
    plugin.page_message(1, 1, "count".into()).unwrap();
    assert_eq!(sink.reply(1), Ok(r#"{"timer":0,"dcs":0}"#.to_string()));
}

#[test]
fn hung_plugin_does_not_delay_other() {
    let host = Host::new().unwrap();
    let (a, sink_a) = start(&host, dcs_perms());
    let (b, sink_b) = start(&host, dcs_perms());
    a.page_message(1, 1, "spin".into()).unwrap();
    b.page_message(1, 1, "echo:x".into()).unwrap();
    assert_eq!(sink_b.reply(1), Ok("x".to_string()));
    // Ordering, not wall time: B answers while A is still spinning. Plugins
    // sharing a worker would answer B only after A's trap.
    assert!(sink_a.state.lock().unwrap().stopped.is_empty());
    sink_a.wait(Duration::from_secs(5), |s| {
        s.stopped.contains(&StopReason::CpuBudget).then_some(())
    });
}

#[test]
fn pending_requests_rejected_on_stop() {
    let host = Host::new().unwrap();
    let (a, sink) = start(&host, dcs_perms());
    a.page_message(1, 1, "spin".into()).unwrap();
    for request in 2..=4 {
        a.page_message(1, request, "echo:x".into()).unwrap();
    }
    for request in 2..=4 {
        assert_eq!(sink.reply(request), Err("plugin stopped".to_string()));
    }
    sink.wait(Duration::from_secs(5), |s| {
        (!s.stopped.is_empty()).then_some(())
    });
    // Later requests are refused synchronously and never reach the sink.
    assert_eq!(
        a.page_message(1, 5, "echo:x".into()),
        Err(PageRejected::Stopped)
    );
    drop(a);
    assert!(!sink.state.lock().unwrap().replies.contains_key(&5));
    assert_eq!(sink.state.lock().unwrap().stopped, [StopReason::CpuBudget]);
}

#[test]
fn timer_respects_minimum() {
    let host = Host::new().unwrap();
    let (plugin, sink) = start(&host, dcs_perms());
    plugin.page_message(1, 1, "timer:10".into()).unwrap();
    sink.reply(1).unwrap();
    std::thread::sleep(Duration::from_millis(1050));
    plugin.page_message(1, 2, "count".into()).unwrap();
    let count = sink.reply(2).unwrap();
    let timer: u32 = count
        .strip_prefix(r#"{"timer":"#)
        .and_then(|s| s.split(',').next())
        .and_then(|s| s.parse().ok())
        .unwrap();
    assert!((8..=11).contains(&timer), "timer fired {timer} times");
}

#[test]
fn post_reaches_sink() {
    let host = Host::new().unwrap();
    let (plugin, sink) = start(&host, dcs_perms());
    plugin.page_message(1, 1, "post:hello".into()).unwrap();
    sink.reply(1).unwrap();
    assert_eq!(sink.state.lock().unwrap().posts, ["hello"]);
}

#[test]
fn stop_calls_guest_stop() {
    let host = Host::new().unwrap();
    let (plugin, sink) = start(&host, dcs_perms());
    plugin.stop();
    let state = sink.state.lock().unwrap();
    assert!(state.logs.contains(&"stop".to_string()), "{:?}", state.logs);
    assert_eq!(state.stopped, [StopReason::Requested]);
}

#[test]
fn start_errors() {
    let host = Host::new().unwrap();
    let sink = Arc::new(TestSink::default());
    // Missing file.
    let mut missing = spec("minimal", dcs_perms());
    missing.wasm_path.set_extension("nope");
    assert!(matches!(
        host.start(missing, sink.clone()),
        Err(StartError::Io(_))
    ));
    // `minimal` imports `ui`, which needs UITab.
    assert!(matches!(
        host.start(spec("minimal", Permissions::default()), sink.clone()),
        Err(StartError::Validation(_))
    ));
    assert!(sink.state.lock().unwrap().stopped.is_empty());
}

#[test]
fn worker_panic_reports_stopped_and_rejects_requests() {
    let host = Host::new().unwrap();
    let sink = Arc::new(TestSink {
        panic_on_post: true,
        ..Default::default()
    });
    let plugin = host
        .start(spec("minimal", dcs_perms()), sink.clone())
        .unwrap();
    plugin.page_message(1, 1, "post:x".into()).unwrap();
    // The request that was in flight when the worker panicked is answered.
    assert_eq!(sink.reply(1), Err("plugin stopped".to_string()));
    // Request 2 is either queued (then rejected) or refused synchronously.
    if plugin.page_message(1, 2, "echo:y".into()).is_ok() {
        assert_eq!(sink.reply(2), Err("plugin stopped".to_string()));
    }
    sink.wait(Duration::from_secs(5), |s| {
        (!s.stopped.is_empty()).then_some(())
    });
    assert_eq!(
        plugin.page_message(1, 3, "echo:z".into()),
        Err(PageRejected::Stopped)
    );
    drop(plugin);
    let state = sink.state.lock().unwrap();
    assert_eq!(
        state.stopped,
        [StopReason::Trap("plugin worker panicked".into())]
    );
    assert!(!state.replies.contains_key(&3));
    assert_eq!(state.order.last(), Some(&"stopped"));
}

#[test]
fn stop_does_not_wait_behind_the_backlog() {
    let host = Host::new().unwrap();
    let (plugin, sink) = start(&host, dcs_perms());
    plugin.page_message(1, 0, "timer:100".into()).unwrap();
    for request in 1..=200 {
        plugin.page_message(1, request, "echo:x".into()).unwrap();
    }
    for _ in 0..50 {
        plugin.dcs_event("Other".into(), "{}".into());
    }
    let started = Instant::now();
    plugin.stop();
    assert!(started.elapsed() < Duration::from_secs(1));
    let state = sink.state.lock().unwrap();
    assert!(state.logs.contains(&"stop".to_string()));
    assert_eq!(state.stopped, [StopReason::Requested]);
    for request in 0..=200 {
        let n = state.reply_log.iter().filter(|r| **r == request).count();
        assert_eq!(n, 1, "request {request} got {n} replies");
    }
}

#[test]
fn stopped_follows_a_slow_log_and_ends_the_sink_calls() {
    let host = Host::new().unwrap();
    let sink = Arc::new(TestSink {
        slow_stop_log: Duration::from_millis(200),
        ..Default::default()
    });
    let plugin = host
        .start(spec("minimal", dcs_perms()), sink.clone())
        .unwrap();
    std::thread::spawn(move || plugin.stop()).join().unwrap();
    let order = sink.state.lock().unwrap().order.clone();
    let begin = order.iter().position(|c| *c == "log_begin").unwrap();
    let end = order.iter().position(|c| *c == "log_end").unwrap();
    let stopped = order.iter().position(|c| *c == "stopped").unwrap();
    assert!(begin < end && end < stopped, "{order:?}");
    assert_eq!(stopped, order.len() - 1, "{order:?}");
}

mod common;

use okb_plugin_host::host::{Host, LogLevel, PluginHandle, PluginSink, PluginSpec, StartError};
use okb_plugin_host::{Permissions, StopReason, new_engine, validate_component};
use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Condvar, Mutex};
use std::time::Duration;

#[derive(Default)]
struct State {
    replies: HashMap<u64, Result<String, String>>,
    logs: Vec<(LogLevel, String)>,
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
                .wait_timeout(state, Duration::from_secs(5))
                .unwrap();
            assert!(!timeout.timed_out(), "no reply to request {request}");
            state = s;
        }
    }

    fn logs(&self) -> Vec<(LogLevel, String)> {
        self.state.lock().unwrap().logs.clone()
    }

    /// Waits up to 2 s for `line` at `level`: stdout/stderr lines arrive from
    /// another thread, after the guest call has returned.
    fn wait_for_log(&self, level: LogLevel, line: &str) {
        let want = (level, line.to_string());
        let deadline = std::time::Instant::now() + Duration::from_secs(2);
        while !self.logs().contains(&want) {
            assert!(
                std::time::Instant::now() < deadline,
                "no {want:?} in {:?}",
                self.logs()
            );
            std::thread::sleep(Duration::from_millis(10));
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
        eprintln!("stopped: {reason}");
    }
    fn log(&self, level: LogLevel, message: &str) {
        self.state
            .lock()
            .unwrap()
            .logs
            .push((level, message.to_string()));
    }
}

/// A fresh directory under the system temp dir, removed on drop.
struct Scratch(PathBuf);

impl Scratch {
    fn new(name: &str) -> Self {
        let dir = std::env::temp_dir().join(format!("okb-storage-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        Self(dir)
    }
}

impl Drop for Scratch {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

fn perms() -> Permissions {
    Permissions {
        ui_tab: true,
        storage_plugin_dir: true,
        ..Default::default()
    }
}

fn spec(data_dir: &Path, permissions: Permissions) -> PluginSpec {
    PluginSpec {
        id: "storage".into(),
        wasm_path: common::guest("storage"),
        data_dir: data_dir.to_path_buf(),
        permissions,
    }
}

fn start(host: &Host, data_dir: &Path) -> (PluginHandle, Arc<Sink>) {
    let sink = Arc::new(Sink::default());
    let handle = host.start(spec(data_dir, perms()), sink.clone()).unwrap();
    (handle, sink)
}

fn call(handle: &PluginHandle, sink: &Sink, request: u64, message: &str) -> Result<String, String> {
    handle.page_message(1, request, message.into()).unwrap();
    sink.reply(request)
}

#[test]
fn storage_round_trip() {
    let scratch = Scratch::new("round-trip");
    let data = scratch.0.join("data");
    let host = Host::new().unwrap();

    let (first, sink) = start(&host, &data);
    assert_eq!(
        call(&first, &sink, 1, "write:a.txt:hello"),
        Ok(String::new())
    );
    first.stop();

    let (second, sink) = start(&host, &data);
    assert_eq!(call(&second, &sink, 1, "read:a.txt"), Ok("hello".into()));
    second.stop();

    assert_eq!(
        std::fs::read_to_string(data.join("a.txt")).unwrap(),
        "hello"
    );
}

#[test]
fn storage_escape_refused() {
    let scratch = Scratch::new("escape");
    let data = scratch.0.join("nested").join("data");
    let drive = std::env::var("SystemDrive").unwrap_or_else(|_| "C:".into());
    let drive_root_file = PathBuf::from(format!("{drive}\\outside.txt"));
    let root_file_existed = drive_root_file.exists();
    // Something above data_dir that a /data mounted too high would expose.
    std::fs::create_dir_all(&data).unwrap();
    std::fs::write(
        data.parent().unwrap().join("sentinel.txt"),
        "sentinel-secret",
    )
    .unwrap();
    let host = Host::new().unwrap();
    let (handle, sink) = start(&host, &data);

    // The host's absolute path of a file next to data_dir, with no symlinks
    // and no `\\?\` prefix.
    let beside = data
        .canonicalize()
        .unwrap()
        .parent()
        .unwrap()
        .join("outside.txt");
    let beside = beside
        .to_string_lossy()
        .trim_start_matches(r"\\?\")
        .to_string();
    let reply = call(&handle, &sink, 1, &format!("escape:{beside}"));
    let parent = call(&handle, &sink, 2, "read-parent");
    handle.stop();

    assert_eq!(reply, Ok("[]".into()));
    assert_eq!(parent, Ok("[]".into()), "the guest saw above /data");
    assert!(!data.parent().unwrap().join("outside.txt").exists());
    assert!(!scratch.0.join("outside.txt").exists());
    assert!(!data.join("outside.txt").exists());
    assert!(root_file_existed || !drive_root_file.exists());
}

#[test]
fn data_dir_created() {
    let scratch = Scratch::new("created");
    let data = scratch.0.join("a").join("b");
    let host = Host::new().unwrap();
    let (handle, _) = start(&host, &data);
    handle.stop();
    assert!(data.is_dir());
}

#[test]
fn uncreatable_data_dir_is_an_io_error() {
    let scratch = Scratch::new("uncreatable");
    let file = scratch.0.join("file");
    std::fs::write(&file, "x").unwrap();
    let host = Host::new().unwrap();
    let result = host.start(spec(&file.join("data"), perms()), Arc::new(Sink::default()));
    assert!(matches!(result, Err(StartError::Io(_))));
}

#[test]
fn without_the_permission_the_storage_guest_is_refused() {
    let scratch = Scratch::new("refused");
    let data = scratch.0.join("data");
    let no_storage = Permissions {
        ui_tab: true,
        ..Default::default()
    };
    let bytes = std::fs::read(common::guest("storage")).unwrap();
    assert!(validate_component(&new_engine().unwrap(), &bytes, &no_storage).is_err());

    let host = Host::new().unwrap();
    let result = host.start(spec(&data, no_storage), Arc::new(Sink::default()));
    assert!(matches!(result, Err(StartError::Validation(_))));
    assert!(!data.exists(), "no data dir without the permission");
}

#[test]
fn stdout_and_stderr_go_to_the_log() {
    let scratch = Scratch::new("stdio");
    let host = Host::new().unwrap();
    let (handle, sink) = start(&host, &scratch.0.join("data"));
    call(&handle, &sink, 1, "print:out-text").unwrap();
    call(&handle, &sink, 2, "eprint:err-text").unwrap();
    // Before stop: lines still in flight at stop may be dropped.
    sink.wait_for_log(LogLevel::Info, "out-text");
    sink.wait_for_log(LogLevel::Warn, "err-text");
    handle.stop();
}

mod common;

use okb_plugin_host::host::{Host, LogLevel, PluginHandle, PluginSink, PluginSpec};
use okb_plugin_host::{Permissions, StopReason, new_engine, validate_component};
use serde_json::{Value, json};
use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Condvar, Mutex};
use std::time::{Duration, Instant};

#[derive(Default)]
struct State {
    posted: Vec<String>,
    replies: HashMap<u64, Result<String, String>>,
}

#[derive(Default)]
struct Sink {
    state: Mutex<State>,
    changed: Condvar,
}

impl Sink {
    /// Waits up to 5 s for a posted message that satisfies `pred`.
    fn wait_posted(&self, pred: impl Fn(&Value) -> bool) -> Value {
        let deadline = Instant::now() + Duration::from_secs(5);
        let mut state = self.state.lock().unwrap();
        loop {
            let found = state
                .posted
                .iter()
                .filter_map(|m| serde_json::from_str::<Value>(m).ok())
                .find(|v| pred(v));
            if let Some(v) = found {
                return v;
            }
            let left = deadline.saturating_duration_since(Instant::now());
            assert!(!left.is_zero(), "no matching post in {:?}", state.posted);
            state = self.changed.wait_timeout(state, left).unwrap().0;
        }
    }

    fn reply(&self, request: u64) -> Result<String, String> {
        let deadline = Instant::now() + Duration::from_secs(5);
        let mut state = self.state.lock().unwrap();
        loop {
            if let Some(r) = state.replies.get(&request) {
                return r.clone();
            }
            let left = deadline.saturating_duration_since(Instant::now());
            assert!(!left.is_zero(), "no reply to request {request}");
            state = self.changed.wait_timeout(state, left).unwrap().0;
        }
    }
}

impl PluginSink for Sink {
    fn post_to_page(&self, _: u64, _: String) {}
    fn post_to_all_pages(&self, message: String) {
        self.state.lock().unwrap().posted.push(message);
        self.changed.notify_all();
    }
    fn page_reply(&self, request: u64, result: Result<String, String>) {
        self.state.lock().unwrap().replies.insert(request, result);
        self.changed.notify_all();
    }
    fn stopped(&self, reason: &StopReason) {
        eprintln!("stopped: {reason}");
    }
    fn log(&self, _: LogLevel, _: &str) {}
}

/// A fresh directory under the system temp dir, removed on drop.
struct Scratch(PathBuf);

impl Scratch {
    fn new(name: &str) -> Self {
        let dir = std::env::temp_dir().join(format!("okb-samples-{name}-{}", std::process::id()));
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

fn manifest_path(sample: &str) -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .join("../../../plugins")
        .join(sample.replace('_', "-"))
        .join("v2.json")
}

fn permissions_from_manifest(path: &Path) -> Permissions {
    let v: Value = serde_json::from_str(&std::fs::read_to_string(path).unwrap()).unwrap();
    let p = &v["Permissions"];
    let flag = |k: &str| p[k].as_bool().unwrap_or(false);
    Permissions {
        ui_tab: flag("UITab"),
        storage_plugin_dir: flag("StoragePluginDir"),
        sim_dcs_read: flag("SimDcsRead"),
        net_http_hosts: p["NetHttp"]["Hosts"].as_array().map(|hosts| {
            hosts
                .iter()
                .map(|h| h.as_str().unwrap().to_string())
                .collect()
        }),
    }
}

fn start(host: &Host, name: &str, data_dir: &Path) -> (PluginHandle, Arc<Sink>) {
    let sink = Arc::new(Sink::default());
    let handle = host
        .start(
            PluginSpec {
                id: name.into(),
                wasm_path: common::sample(name),
                data_dir: data_dir.to_path_buf(),
                permissions: permissions_from_manifest(&manifest_path(name)),
            },
            sink.clone(),
        )
        .unwrap();
    (handle, sink)
}

const SAMPLES: [&str; 3] = ["moving_map", "fuel_ladder", "flight_log"];

#[test]
fn samples_validate() {
    let engine = new_engine().unwrap();
    for name in SAMPLES {
        let bytes = std::fs::read(common::sample(name)).unwrap();
        let perms = permissions_from_manifest(&manifest_path(name));
        validate_component(&engine, &bytes, &perms).unwrap_or_else(|e| panic!("{name}: {e}"));
        assert_eq!(perms.storage_plugin_dir, name != "moving_map", "{name}");
        // So that the samples ask for nothing they don't use
        let no_storage = Permissions {
            storage_plugin_dir: false,
            ..perms.clone()
        };
        assert_eq!(
            validate_component(&engine, &bytes, &no_storage).is_err(),
            perms.storage_plugin_dir,
            "{name} without storage.plugin-dir"
        );
    }
}

#[test]
fn moving_map_posts_state() {
    let scratch = Scratch::new("map");
    let host = Host::new().unwrap();
    let (handle, sink) = start(&host, "moving_map", &scratch.0.join("data"));
    handle.dcs_event(
        "SelfData".into(),
        json!({
            "Position": {"x": 100.5, "y": 2000, "z": -50},
            "LatLongAlt": {"Lat": 41.6, "Long": 41.6, "Alt": 2000},
            "Heading": 1.0
        })
        .to_string(),
    );
    let state = sink.wait_posted(|v| v["ownShip"]["x"] == 100.5);
    assert!(state.get("settings").is_none(), "{state}");
    handle.stop();
}

#[test]
fn fuel_ladder_round_trip() {
    let scratch = Scratch::new("ladder");
    let host = Host::new().unwrap();
    let (handle, sink) = start(&host, "fuel_ladder", &scratch.0.join("data"));
    handle.dcs_event(
        "FuelState".into(),
        r#"{"fuel_internal":1000,"fuel_external":200}"#.into(),
    );
    handle.dcs_event(
        "Route".into(),
        r#"{"goto_point":{"world_point":{"x":2,"y":0,"z":2}},"route":[{"world_point":{"x":1,"y":100,"z":1}},{"world_point":{"x":2,"y":0,"z":2}}]}"#.into(),
    );
    handle
        .page_message(1, 1, r#"{"type":"get"}"#.into())
        .unwrap();
    let reply: Value = serde_json::from_str(&sink.reply(1).unwrap()).unwrap();
    assert_eq!(reply["type"], "status");
    assert_eq!(reply["total"], 1200.0);
    handle.stop();
}

#[test]
fn flight_log_writes_on_stop() {
    let scratch = Scratch::new("log");
    let data = scratch.0.join("data");
    let host = Host::new().unwrap();
    let (handle, sink) = start(&host, "flight_log", &data);
    handle.dcs_event("SimulationStart".into(), "{}".into());
    // A sortie with no track and no elapsed time is dropped, so advance time
    // from 0, as a real start does.
    handle.dcs_event(
        "MissionTime".into(),
        r#"{"startTime":0,"secondsSinceStart":0,"currentTime":36000,"utcOffset":4}"#.into(),
    );
    handle.dcs_event(
        "MissionTime".into(),
        r#"{"startTime":0,"secondsSinceStart":10,"currentTime":36000,"utcOffset":4}"#.into(),
    );
    // `stop` discards queued events, so wait until the events were handled
    // (the queue is in order) by asking for the open sortie.
    handle
        .page_message(1, 1, r#"{"type":"current"}"#.into())
        .unwrap();
    let current: Value = serde_json::from_str(&sink.reply(1).unwrap()).unwrap();
    assert_eq!(current["end_s"], 10.0, "{current}");
    handle.stop();

    // The page is told about the new sortie even though the mission "ended"
    // by the back end stopping.
    let listed = sink.wait_posted(|v| v["type"] == "sorties");
    assert_eq!(listed["sorties"].as_array().unwrap().len(), 1, "{listed}");

    let text = std::fs::read_to_string(data.join("sorties.jsonl")).unwrap();
    let lines: Vec<&str> = text.lines().collect();
    assert_eq!(lines.len(), 1, "{text:?}");
    let sortie: Value = serde_json::from_str(lines[0]).unwrap();
    assert!(sortie.get("start_s").is_some(), "{sortie}");
}

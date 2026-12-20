//! Test guest for okb-plugin-host: `ui` plus `wasi:filesystem` only (no HTTP).

wit_bindgen::generate!({
    path: "../../crates/okb-plugin-host/wit",
    world: "plugin",
});

use openkneeboard::plugin::host::{self, LogLevel};

struct Storage;

impl Guest for Storage {
    fn start() {
        host::log(LogLevel::Info, "start");
    }

    fn stop() {
        host::log(LogLevel::Info, "stop");
    }

    fn on_page_message(_page: u64, message: String) -> Result<String, String> {
        if let Some(rest) = message.strip_prefix("write:") {
            let (name, text) = rest.split_once(':').ok_or("expected write:<name>:<text>")?;
            return std::fs::write(format!("/data/{name}"), text)
                .map(|()| String::new())
                .map_err(|e| e.to_string());
        }
        if let Some(name) = message.strip_prefix("read:") {
            return std::fs::read_to_string(format!("/data/{name}")).map_err(|e| e.to_string());
        }
        // What a guest can see of the host directory above /data: the output
        // is empty unless /data is mounted too high.
        if message == "read-parent" {
            let mut seen = Vec::new();
            for path in ["/data/../sentinel.txt", "/data/sentinel.txt"] {
                seen.extend(std::fs::read_to_string(path));
            }
            for dir in ["/data", "/data/.."] {
                if let Ok(entries) = std::fs::read_dir(dir) {
                    seen.extend(
                        entries
                            .flatten()
                            .map(|e| e.file_name().to_string_lossy().into_owned())
                            .filter(|n| n.contains("sentinel")),
                    );
                }
            }
            return Ok(format!("{seen:?}"));
        }
        if let Some(text) = message.strip_prefix("print:") {
            println!("{text}");
            return Ok(String::new());
        }
        if let Some(text) = message.strip_prefix("eprint:") {
            eprintln!("{text}");
            return Ok(String::new());
        }
        // "escape" or "escape:<absolute host path>": which writes outside
        // /data succeeded.
        if let Some(extra) = message.strip_prefix("escape") {
            let mut paths = vec![
                "../outside.txt".to_string(),
                "..\\outside.txt".to_string(),
                "/outside.txt".to_string(),
                "C:\\outside.txt".to_string(),
                "/data/../outside.txt".to_string(),
            ];
            paths.extend(extra.strip_prefix(':').map(str::to_string));
            let ok: Vec<&String> = paths
                .iter()
                .filter(|p| std::fs::write(p, "x").is_ok())
                .collect();
            return Ok(format!("{ok:?}"));
        }
        Err(format!("unknown message: {message}"))
    }

    fn on_dcs_event(_name: String, _payload: String) {}

    fn on_timer() {}
}

export!(Storage);

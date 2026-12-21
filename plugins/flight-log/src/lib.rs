//! Flight log sample: records each sortie's track and lists them in a page.
pub mod log;

#[cfg(target_family = "wasm")]
mod glue {
    use crate::log::{FlightLog, Sortie, summaries};
    use sample_common::storage::{self, DATA_DIR};
    use std::cell::RefCell;

    wit_bindgen::generate!({
        path: "../../rust/crates/okb-plugin-host/wit",
        world: "plugin",
    });

    thread_local! {
        static STATE: RefCell<FlightLog> = RefCell::new(FlightLog::default());
    }

    const FILE: &str = "sorties.jsonl";

    /// Reads every stored sortie; bad lines are skipped, a missing file is empty.
    fn read_all() -> Vec<Sortie> {
        std::fs::read_to_string(format!("{DATA_DIR}/{FILE}"))
            .unwrap_or_default()
            .lines()
            .filter_map(|l| serde_json::from_str(l).ok())
            .collect()
    }

    fn store(s: &Sortie) {
        if let Ok(line) = serde_json::to_string(s) {
            // A failed write only loses this sortie.
            let _ = storage::append_line(FILE, &line);
        }
    }

    struct FlightLogPlugin;

    impl Guest for FlightLogPlugin {
        fn start() {}

        fn stop() {
            if let Some(s) = STATE.with_borrow_mut(|l| l.finish()) {
                store(&s);
                // Pages stay open after the mission ends: show the new sortie.
                openkneeboard::plugin::ui::post_to_all_pages(&summaries(&read_all()));
            }
        }

        fn on_page_message(_page: u64, message: String) -> Result<String, String> {
            let v: serde_json::Value = serde_json::from_str(&message).map_err(|e| e.to_string())?;
            match v["type"].as_str() {
                Some("list") => Ok(summaries(&read_all())),
                Some("get") => {
                    let i = v["index"].as_u64().ok_or("no such sortie")? as usize;
                    let s = read_all().into_iter().nth(i).ok_or("no such sortie")?;
                    serde_json::to_string(&s).map_err(|e| e.to_string())
                }
                Some("current") => STATE.with_borrow(|l| {
                    serde_json::to_string(&l.current()).map_err(|e| e.to_string())
                }),
                _ => Err("unknown message".into()),
            }
        }

        fn on_dcs_event(name: String, payload: String) {
            if let Some(s) = STATE.with_borrow_mut(|l| l.apply(&name, &payload)) {
                store(&s);
                openkneeboard::plugin::ui::post_to_all_pages(&summaries(&read_all()));
            }
        }

        fn on_timer() {}
    }

    export!(FlightLogPlugin);
}

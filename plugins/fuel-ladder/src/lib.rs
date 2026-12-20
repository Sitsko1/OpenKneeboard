//! Fuel ladder sample: planned fuel per waypoint against the actual total.
pub mod ladder;

#[cfg(target_family = "wasm")]
mod glue {
    use crate::ladder::{Ladder, Saved};
    use sample_common::storage;
    use std::cell::RefCell;

    wit_bindgen::generate!({
        path: "../../rust/crates/okb-plugin-host/wit",
        world: "plugin",
    });

    thread_local! {
        static STATE: RefCell<Ladder> = RefCell::new(Ladder::default());
    }

    const STATE_FILE: &str = "state.json";

    fn save() {
        let saved = STATE.with_borrow(|l| l.saved());
        // A failed write only loses persistence, not the live state.
        let _ = storage::write_json(STATE_FILE, &saved);
    }

    struct FuelLadder;

    impl Guest for FuelLadder {
        fn start() {
            if let Some(s) = storage::read_json::<Saved>(STATE_FILE) {
                STATE.with_borrow_mut(|l| l.restore(s));
            }
        }

        fn stop() {
            save();
        }

        fn on_page_message(_page: u64, message: String) -> Result<String, String> {
            let (reply, changed) = STATE.with_borrow_mut(|l| {
                let before = l.saved().plan;
                let reply = l.handle_page(&message)?;
                Ok::<_, String>((reply, l.saved().plan != before))
            })?;
            if changed {
                save();
                openkneeboard::plugin::ui::post_to_all_pages(&reply);
            }
            Ok(reply)
        }

        fn on_dcs_event(name: String, payload: String) {
            if let Some(status) =
                STATE.with_borrow_mut(|l| l.apply(&name, &payload).then(|| l.status()))
            {
                openkneeboard::plugin::ui::post_to_all_pages(&status);
            }
        }

        fn on_timer() {}
    }

    export!(FuelLadder);
}

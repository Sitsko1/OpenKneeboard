//! Moving map sample: DCS own ship, route and bullseye on a canvas.
pub mod map;

#[cfg(target_family = "wasm")]
mod glue {
    use crate::map::{MapSettings, MapState};
    use sample_common::storage;
    use std::cell::RefCell;

    wit_bindgen::generate!({
        path: "../../rust/crates/okb-plugin-host/wit",
        world: "plugin",
    });

    thread_local! {
        static STATE: RefCell<MapState> = RefCell::new(MapState::default());
    }

    const SETTINGS_FILE: &str = "settings.json";

    struct MovingMap;

    impl Guest for MovingMap {
        fn start() {
            if let Some(s) = storage::read_json::<MapSettings>(SETTINGS_FILE) {
                STATE.with_borrow_mut(|st| st.settings = s);
            }
        }

        fn stop() {}

        fn on_page_message(_page: u64, message: String) -> Result<String, String> {
            let (reply, changed, settings) = STATE.with_borrow_mut(|st| {
                let before = st.settings.clone();
                let reply = st.handle_page(&message)?;
                Ok::<_, String>((reply, st.settings != before, st.settings.clone()))
            })?;
            if changed {
                // A failed write only loses persistence, not the live settings.
                let _ = storage::write_json(SETTINGS_FILE, &settings);
                openkneeboard::plugin::ui::post_to_all_pages(&reply);
            }
            Ok(reply)
        }

        fn on_dcs_event(name: String, payload: String) {
            if let Some(snapshot) =
                STATE.with_borrow_mut(|st| st.apply(&name, &payload).then(|| st.snapshot()))
            {
                openkneeboard::plugin::ui::post_to_all_pages(&snapshot);
            }
        }

        fn on_timer() {}
    }

    export!(MovingMap);
}

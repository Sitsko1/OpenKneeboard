//! Moving map sample: DCS own ship, route and bullseye on a canvas.
pub mod map;

#[cfg(target_family = "wasm")]
mod glue {
    use crate::map::MapState;
    use std::cell::RefCell;

    wit_bindgen::generate!({
        path: "../../rust/crates/okb-plugin-host/wit",
        world: "plugin",
    });

    thread_local! {
        static STATE: RefCell<MapState> = RefCell::new(MapState::default());
    }

    struct MovingMap;

    impl Guest for MovingMap {
        fn start() {}

        fn stop() {}

        fn on_page_message(_page: u64, message: String) -> Result<String, String> {
            STATE.with_borrow(|st| st.handle_page(&message))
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

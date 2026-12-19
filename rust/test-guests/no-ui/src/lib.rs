//! Test guest built against `plugin-no-ui`: no `ui` import. Echo only.

wit_bindgen::generate!({
    path: "../../crates/okb-plugin-host/wit",
    world: "plugin-no-ui",
});

struct NoUi;

impl Guest for NoUi {
    fn start() {}
    fn stop() {}

    fn on_page_message(_page: u64, message: String) -> Result<String, String> {
        message
            .strip_prefix("echo:")
            .map(str::to_string)
            .ok_or_else(|| format!("unknown message: {message}"))
    }

    fn on_dcs_event(_name: String, _payload: String) {}
    fn on_timer() {}
}

export!(NoUi);

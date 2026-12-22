//! Map state and the page protocol, free of host calls so it is testable.
use sample_common::dcs::{OwnShip, Point, Route, parse_bullseye, parse_route, parse_self_data};
use serde::{Deserialize, Serialize};

#[derive(Default, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct MapState {
    own_ship: Option<OwnShip>,
    route: Option<Route>,
    bullseye: Option<Point>,
}

#[derive(Deserialize)]
#[serde(tag = "type", rename_all = "lowercase")]
enum PageMessage {
    Get,
}

impl MapState {
    /// Returns true if the snapshot changed. Unparseable payloads (including
    /// `null`) keep the previous value.
    pub fn apply(&mut self, name: &str, payload: &str) -> bool {
        fn set<T: PartialEq>(slot: &mut Option<T>, new: Option<T>) -> bool {
            match new {
                Some(v) if slot.as_ref() != Some(&v) => {
                    *slot = Some(v);
                    true
                }
                _ => false,
            }
        }
        match name {
            "SelfData" => set(&mut self.own_ship, parse_self_data(payload)),
            "Route" => set(&mut self.route, parse_route(payload)),
            "Bullseye" => set(&mut self.bullseye, parse_bullseye(payload)),
            _ => false,
        }
    }

    pub fn snapshot(&self) -> String {
        let mut v = serde_json::to_value(self).expect("MapState serializes");
        v["type"] = "state".into();
        v.to_string()
    }

    pub fn handle_page(&self, message: &str) -> Result<String, String> {
        match serde_json::from_str(message) {
            Ok(PageMessage::Get) => Ok(self.snapshot()),
            Err(_) => Err("unknown message".into()),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::Value;

    const SELF: &str = r#"{"Position":{"x":100.5,"y":2000,"z":-50},"LatLongAlt":{"Lat":41.6,"Long":41.6,"Alt":2000},"Heading":1.5708}"#;
    const ROUTE: &str = r#"{"goto_point":{"world_point":{"x":2,"y":0,"z":2}},"route":[{"world_point":{"x":1,"y":100,"z":1}},{"world_point":{"x":2,"y":0,"z":2}}]}"#;

    fn snap(s: &MapState) -> Value {
        serde_json::from_str(&s.snapshot()).unwrap()
    }

    #[test]
    fn self_data_changes_once() {
        let mut s = MapState::default();
        assert!(s.apply("SelfData", SELF));
        assert_eq!(snap(&s)["ownShip"]["x"], 100.5);
        assert!(!s.apply("SelfData", SELF));
    }

    #[test]
    fn route_and_bullseye() {
        let mut s = MapState::default();
        assert!(s.apply("Route", ROUTE));
        assert!(s.apply("Bullseye", r#"{"x":10,"y":20}"#));
        let v = snap(&s);
        assert_eq!(v["route"]["waypoints"].as_array().unwrap().len(), 2);
        assert_eq!(v["bullseye"]["z"], 20.0);
    }

    #[test]
    fn null_keeps_previous() {
        let mut s = MapState::default();
        s.apply("SelfData", SELF);
        assert!(!s.apply("SelfData", "null"));
        assert_eq!(snap(&s)["ownShip"]["x"], 100.5);
    }

    #[test]
    fn fresh_snapshot() {
        let v = snap(&MapState::default());
        assert_eq!(v["type"], "state");
        assert!(v["ownShip"].is_null());
        assert!(v["route"].is_null());
        // The page gets those from OpenKneeboard
        assert!(v.get("settings").is_none());
    }

    #[test]
    fn page_messages() {
        let mut s = MapState::default();
        s.apply("SelfData", SELF);
        assert_eq!(s.handle_page(r#"{"type":"get"}"#).unwrap(), s.snapshot());
        for unknown in [
            "{}",
            r#"{"type":"settings","settings":{"scale_m_per_px":25,"grid_m":5000,"tile_url":null}}"#,
        ] {
            assert_eq!(s.handle_page(unknown), Err("unknown message".to_string()));
        }
    }
}

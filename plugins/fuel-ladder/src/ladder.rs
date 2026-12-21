//! Ladder state and the page protocol, free of host calls so it is testable.
use sample_common::dcs::{
    FuelRaw, Route, parse_fuel_state, parse_json_string, parse_mission_seconds, parse_route,
};
use sample_common::fuel;
use serde::{Deserialize, Serialize};
use serde_json::json;

#[derive(Clone, Debug, Default, PartialEq, Serialize, Deserialize)]
pub struct Plan {
    /// Per waypoint, in kg when the aircraft's units are known, else raw.
    pub planned: Vec<Option<f64>>,
}

#[derive(Clone, Debug, Default, PartialEq, Serialize, Deserialize)]
pub struct Saved {
    pub plan: Plan,
    pub history: Vec<(f64, f64)>,
}

#[derive(Default)]
pub struct Ladder {
    aircraft: Option<String>,
    route: Option<Route>,
    fuel_raw: Option<FuelRaw>,
    plan: Plan,
    history: Vec<(f64, f64)>,
}

#[derive(Deserialize)]
#[serde(tag = "type", rename_all = "lowercase")]
enum PageMessage {
    Get,
    Plan { planned: Vec<Option<f64>> },
}

/// Minimum mission seconds between history samples.
const SAMPLE_INTERVAL_S: f64 = 30.0;
/// History kept: 4 hours at the sample interval.
const MAX_HISTORY: usize = 480;

impl Ladder {
    /// Returns true if the status changed. Unparseable payloads keep the
    /// previous value.
    pub fn apply(&mut self, name: &str, payload: &str) -> bool {
        let before = self.status();
        match name {
            "Aircraft" => {
                if let Some(a) = parse_json_string(payload) {
                    // A different aircraft's fuel history is meaningless.
                    if self.aircraft.as_ref().is_some_and(|old| *old != a) {
                        self.history.clear();
                    }
                    self.aircraft = Some(a);
                }
            }
            "Route" => {
                if let Some(r) = parse_route(payload) {
                    self.route = Some(r);
                }
            }
            "FuelState" => {
                if let Some(f) = parse_fuel_state(payload) {
                    self.fuel_raw = Some(f);
                }
            }
            "MissionTime" => {
                if let Some(t) = parse_mission_seconds(payload) {
                    self.sample(t);
                }
            }
            _ => return false,
        }
        self.status() != before
    }

    fn sample(&mut self, t: f64) {
        // A mission restart: time went backwards.
        if self.history.last().is_some_and(|&(last, _)| t < last) {
            self.history.clear();
        }
        let due = self
            .history
            .last()
            .is_none_or(|&(last, _)| t - last >= SAMPLE_INTERVAL_S);
        if let (true, Some(total)) = (due, self.total()) {
            self.history.push((t, total));
            if self.history.len() > MAX_HISTORY {
                self.history.remove(0);
            }
        }
    }

    fn units_known(&self) -> bool {
        self.aircraft
            .as_deref()
            .is_some_and(|a| fuel::to_kg(a, 0.0).is_some())
    }

    /// Internal plus external, in kg when the units are known, else raw.
    fn total(&self) -> Option<f64> {
        let f = self.fuel_raw.as_ref()?;
        let raw = f.internal + f.external;
        Some(
            self.aircraft
                .as_deref()
                .and_then(|a| fuel::to_kg(a, raw))
                .unwrap_or(raw),
        )
    }

    pub fn status(&self) -> String {
        let current = self.route.as_ref().and_then(|r| r.current);
        let total = self.total();
        let planned = current.and_then(|c| self.plan.planned.get(c).copied().flatten());
        let delta = total.zip(planned).map(|(t, p)| t - p);
        json!({
            "type": "status",
            "aircraft": self.aircraft,
            "fuelUnitsKnown": self.units_known(),
            "current": current,
            "total": total,
            "planned": planned,
            "delta": delta,
            "waypointCount": self.route.as_ref().map_or(0, |r| r.waypoints.len()),
            "plan": self.plan.planned,
            "history": self.history,
        })
        .to_string()
    }

    pub fn handle_page(&mut self, message: &str) -> Result<String, String> {
        match serde_json::from_str(message) {
            Ok(PageMessage::Get) => {}
            Ok(PageMessage::Plan { planned }) => self.plan = Plan { planned },
            Err(_) => return Err("unknown message".into()),
        }
        Ok(self.status())
    }

    pub fn saved(&self) -> Saved {
        Saved {
            plan: self.plan.clone(),
            history: self.history.clone(),
        }
    }

    pub fn restore(&mut self, s: Saved) {
        self.plan = s.plan;
        self.history = s.history;
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::Value;

    const ROUTE: &str = r#"{"goto_point":{"world_point":{"x":2,"y":0,"z":2}},"route":[{"world_point":{"x":1,"y":100,"z":1}},{"world_point":{"x":2,"y":0,"z":2}}]}"#;
    const FUEL: &str = r#"{"fuel_internal":1000,"fuel_external":200}"#;

    fn status(l: &Ladder) -> Value {
        serde_json::from_str(&l.status()).unwrap()
    }

    #[test]
    fn unknown_units_delta() {
        let mut l = Ladder::default();
        l.apply("Aircraft", r#""NoSuchAircraft""#);
        l.apply("FuelState", FUEL);
        l.apply("Route", ROUTE);
        l.handle_page(r#"{"type":"plan","planned":[null,1100]}"#)
            .unwrap();
        let v = status(&l);
        assert_eq!(v["type"], "status");
        assert_eq!(v["fuelUnitsKnown"], false);
        assert_eq!(v["current"], 1);
        assert_eq!(v["total"], 1200.0);
        assert_eq!(v["planned"], 1100.0);
        assert_eq!(v["delta"], 100.0);
        assert_eq!(v["waypointCount"], 2);
    }

    #[test]
    fn no_fuel_state() {
        let mut l = Ladder::default();
        l.apply("Route", ROUTE);
        let v = status(&l);
        assert!(v["total"].is_null());
        assert!(v["delta"].is_null());
    }

    #[test]
    fn history_every_30s_and_restart() {
        let mut l = Ladder::default();
        l.apply("FuelState", FUEL);
        for t in [0, 10, 31, 65] {
            l.apply("MissionTime", &format!(r#"{{"secondsSinceStart":{t}}}"#));
        }
        let times: Vec<f64> = l.saved().history.iter().map(|h| h.0).collect();
        assert_eq!(times, [0.0, 31.0, 65.0]);
        l.apply("MissionTime", r#"{"secondsSinceStart":5}"#);
        assert_eq!(l.saved().history, [(5.0, 1200.0)]);
    }

    #[test]
    fn history_is_capped() {
        let mut l = Ladder::default();
        l.apply("FuelState", FUEL);
        for i in 0..(MAX_HISTORY + 20) {
            l.apply(
                "MissionTime",
                &format!(r#"{{"secondsSinceStart":{}}}"#, i * 30),
            );
        }
        let h = l.saved().history;
        assert_eq!(h.len(), MAX_HISTORY);
        assert_eq!(h[0].0, 20.0 * 30.0);
    }

    #[test]
    fn aircraft_change_clears_history() {
        let mut l = Ladder::default();
        l.apply("Aircraft", r#""F-16C""#);
        l.apply("FuelState", FUEL);
        l.apply("MissionTime", r#"{"secondsSinceStart":1}"#);
        // The first Aircraft after a restart keeps the restored history.
        l.apply("Aircraft", r#""F-16C""#);
        assert_eq!(l.saved().history.len(), 1);
        l.apply("Aircraft", r#""FA-18C_hornet""#);
        assert!(l.saved().history.is_empty());
    }

    #[test]
    fn saved_round_trip() {
        let mut l = Ladder::default();
        l.apply("FuelState", FUEL);
        l.apply("MissionTime", r#"{"secondsSinceStart":1}"#);
        l.handle_page(r#"{"type":"plan","planned":[null,900]}"#)
            .unwrap();
        let s = l.saved();
        assert_eq!(s.plan.planned, [None, Some(900.0)]);
        let mut m = Ladder::default();
        m.restore(s.clone());
        assert_eq!(m.saved(), s);
    }

    #[test]
    fn page_messages() {
        let mut l = Ladder::default();
        assert_eq!(l.handle_page(r#"{"type":"get"}"#).unwrap(), l.status());
        assert!(l.handle_page("{}").is_err());
    }
}

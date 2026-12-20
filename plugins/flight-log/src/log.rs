//! Sortie recording, free of host calls so it is testable.
use sample_common::dcs::{parse_json_string, parse_mission_seconds, parse_self_data};
use serde::{Deserialize, Serialize};
use serde_json::json;

#[derive(Serialize, Deserialize, Clone, PartialEq, Debug)]
pub struct Sortie {
    pub mission: Option<String>,
    pub aircraft: Option<String>,
    pub start_s: f64,
    pub end_s: f64,
    /// x, z, altitude in meters.
    pub track: Vec<[f64; 3]>,
}

#[derive(Default)]
pub struct FlightLog {
    current: Option<Sortie>,
    mission: Option<String>,
    aircraft: Option<String>,
    last_sample_s: Option<f64>,
    /// The open sortie's start comes from the first MissionTime.
    start_unset: bool,
}

/// Minimum mission seconds between track points.
const SAMPLE_INTERVAL_S: f64 = 30.0;

impl FlightLog {
    fn open(&mut self, start_s: f64) {
        self.last_sample_s = None;
        self.start_unset = false;
        self.current = Some(Sortie {
            mission: self.mission.clone(),
            aircraft: self.aircraft.clone(),
            start_s,
            end_s: start_s,
            track: vec![],
        });
    }

    pub fn current(&self) -> Option<&Sortie> {
        self.current.as_ref()
    }

    /// Returns a closed sortie when one ends. Unparseable payloads are ignored.
    pub fn apply(&mut self, name: &str, payload: &str) -> Option<Sortie> {
        match name {
            "SimulationStart" => {
                let closed = self.finish();
                self.open(0.0);
                // A replayed start (back-end restart) is mid-mission.
                self.start_unset = true;
                return closed;
            }
            "MissionTime" => {
                if let Some(t) = parse_mission_seconds(payload) {
                    match &mut self.current {
                        Some(s) => {
                            if self.start_unset {
                                self.start_unset = false;
                                s.start_s = t;
                            }
                            s.end_s = t;
                        }
                        // Time 0 is the load screen or the instant before
                        // SimulationStart, not a mid-mission start.
                        None if t > 0.0 => self.open(t),
                        None => {}
                    }
                }
            }
            "Mission" => {
                if let Some(m) = parse_json_string(payload) {
                    self.mission = Some(m.clone());
                    if let Some(s) = &mut self.current {
                        s.mission = Some(m);
                    }
                }
            }
            "Aircraft" => {
                if let Some(a) = parse_json_string(payload) {
                    self.aircraft = Some(a.clone());
                    if let Some(s) = &mut self.current {
                        s.aircraft = Some(a);
                    }
                }
            }
            "SelfData" => {
                if let (Some(s), Some(p)) = (&mut self.current, parse_self_data(payload)) {
                    let due = self
                        .last_sample_s
                        .is_none_or(|l| s.end_s - l >= SAMPLE_INTERVAL_S);
                    if due {
                        self.last_sample_s = Some(s.end_s);
                        s.track.push([p.x, p.z, p.alt_m]);
                    }
                }
            }
            _ => {}
        }
        None
    }

    /// Closes the open sortie, for `stop()`. A sortie in which nothing
    /// happened (no track, no time passed) is dropped.
    pub fn finish(&mut self) -> Option<Sortie> {
        self.current
            .take()
            .filter(|s| !s.track.is_empty() || s.end_s != s.start_s)
    }
}

/// Horizontal (x, z) length of the track in meters.
fn distance_m(track: &[[f64; 3]]) -> f64 {
    track
        .windows(2)
        .map(|w| (w[1][0] - w[0][0]).hypot(w[1][1] - w[0][1]))
        .sum()
}

/// The list reply, newest first. `index` is the position in `sorties`.
pub fn summaries(sorties: &[Sortie]) -> String {
    let list: Vec<_> = sorties
        .iter()
        .enumerate()
        .rev()
        .map(|(index, s)| {
            json!({
                "index": index,
                "mission": s.mission,
                "aircraft": s.aircraft,
                "start_s": s.start_s,
                "end_s": s.end_s,
                "points": s.track.len(),
                "distance_m": distance_m(&s.track),
            })
        })
        .collect();
    json!({"type": "sorties", "sorties": list}).to_string()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn self_data(x: f64) -> String {
        format!(
            r#"{{"Position":{{"x":{x},"y":0,"z":2}},"LatLongAlt":{{"Lat":0,"Long":0,"Alt":300}},"Heading":0}}"#
        )
    }
    fn time(t: f64) -> String {
        format!(r#"{{"secondsSinceStart":{t}}}"#)
    }

    #[test]
    fn sortie_with_track() {
        let mut l = FlightLog::default();
        l.apply("Mission", r#""Caucasus""#);
        l.apply("Aircraft", r#""F-16C""#);
        l.apply("SimulationStart", "{}");
        l.apply("MissionTime", &time(0.0));
        l.apply("SelfData", &self_data(1.0));
        l.apply("MissionTime", &time(10.0));
        l.apply("SelfData", &self_data(5.0)); // under 30 s: skipped
        l.apply("MissionTime", &time(40.0));
        l.apply("SelfData", &self_data(9.0));
        let s = l.finish().unwrap();
        assert_eq!(s.mission.as_deref(), Some("Caucasus"));
        assert_eq!(s.aircraft.as_deref(), Some("F-16C"));
        assert_eq!(s.track, vec![[1.0, 2.0, 300.0], [9.0, 2.0, 300.0]]);
        assert_eq!(s.end_s, 40.0);
        assert!(l.finish().is_none());
    }

    #[test]
    fn restart_closes_open_sortie() {
        let mut l = FlightLog::default();
        assert!(l.apply("SimulationStart", "{}").is_none());
        l.apply("MissionTime", &time(0.0)); // a real start reports time ~0
        l.apply("MissionTime", &time(100.0));
        let closed = l.apply("SimulationStart", "{}").unwrap();
        assert_eq!(closed.end_s, 100.0);
        assert_eq!(l.current().unwrap().end_s, 0.0);
    }

    #[test]
    fn replayed_start_uses_first_mission_time() {
        // A back-end restart replays the cached SimulationStart, then the
        // latest MissionTime: the sortie starts there, not at 0.
        let mut l = FlightLog::default();
        l.apply("SimulationStart", "{}");
        l.apply("MissionTime", &time(1200.0));
        l.apply("MissionTime", &time(1260.0));
        let s = l.finish().unwrap();
        assert_eq!((s.start_s, s.end_s), (1200.0, 1260.0));
    }

    #[test]
    fn mid_mission_start() {
        let mut l = FlightLog::default();
        l.apply("MissionTime", &time(50.0));
        assert_eq!(l.current().unwrap().start_s, 50.0);
    }

    #[test]
    fn no_self_data_gives_empty_track() {
        let mut l = FlightLog::default();
        l.apply("SimulationStart", "{}");
        l.apply("MissionTime", &time(0.0));
        l.apply("MissionTime", &time(5.0));
        assert!(l.finish().unwrap().track.is_empty());
    }

    #[test]
    fn newest_first() {
        let s = |m: &str| Sortie {
            mission: Some(m.into()),
            aircraft: None,
            start_s: 0.0,
            end_s: 1.0,
            track: vec![],
        };
        let v: serde_json::Value = serde_json::from_str(&summaries(&[s("a"), s("b")])).unwrap();
        assert_eq!(v["sorties"][0]["mission"], "b");
        assert_eq!(v["sorties"][0]["index"], 1);
        assert_eq!(v["sorties"][1]["mission"], "a");
        assert_eq!(v["sorties"][0]["distance_m"], 0.0);
    }

    #[test]
    fn distance_is_horizontal_track_length() {
        let s = Sortie {
            mission: None,
            aircraft: None,
            start_s: 0.0,
            end_s: 1.0,
            track: vec![[0.0, 0.0, 100.0], [3.0, 4.0, 900.0], [3.0, 14.0, 0.0]],
        };
        let v: serde_json::Value = serde_json::from_str(&summaries(&[s])).unwrap();
        assert_eq!(v["sorties"][0]["distance_m"], 15.0);
    }

    #[test]
    fn time_zero_before_start_makes_no_bogus_sortie() {
        let mut l = FlightLog::default();
        l.apply("MissionTime", &time(0.0));
        assert!(l.current().is_none());
        assert!(l.apply("SimulationStart", "{}").is_none());
        l.apply("MissionTime", &time(0.0));
        l.apply("MissionTime", &time(10.0));
        let s = l.finish().unwrap();
        assert_eq!((s.start_s, s.end_s), (0.0, 10.0));
        assert!(s.track.is_empty());
    }

    #[test]
    fn double_start_drops_empty_first() {
        let mut l = FlightLog::default();
        l.apply("SimulationStart", "{}");
        assert!(l.apply("SimulationStart", "{}").is_none());
    }

    #[test]
    fn throttle_resets_after_restart() {
        let mut l = FlightLog::default();
        l.apply("SimulationStart", "{}");
        l.apply("SelfData", &self_data(1.0));
        l.apply("SimulationStart", "{}");
        l.apply("SelfData", &self_data(2.0));
        assert_eq!(l.finish().unwrap().track.len(), 1);
    }

    #[test]
    fn self_data_without_sortie_is_ignored() {
        let mut l = FlightLog::default();
        l.apply("SelfData", &self_data(1.0));
        assert!(l.current().is_none());
    }
}

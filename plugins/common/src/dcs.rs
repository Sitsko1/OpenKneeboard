//! Parsers for DCS payloads delivered through `SimDcsRead`. Each returns
//! `None` for JSON that doesn't parse or a missing field.
use serde::Serialize;
use serde_json::Value;

#[derive(Clone, Debug, PartialEq, Serialize)]
pub struct OwnShip {
    pub x: f64,
    pub z: f64,
    pub alt_m: f64,
    pub heading_rad: f64,
    pub lat: f64,
    pub lon: f64,
}

#[derive(Clone, Debug, PartialEq, Serialize)]
pub struct Waypoint {
    pub x: f64,
    pub z: f64,
    pub alt_m: f64,
}

#[derive(Clone, Debug, PartialEq, Serialize)]
pub struct Route {
    pub waypoints: Vec<Waypoint>,
    pub current: Option<usize>,
}

#[derive(Clone, Debug, PartialEq, Serialize)]
pub struct Point {
    pub x: f64,
    pub z: f64,
}

#[derive(Clone, Debug, PartialEq, Serialize)]
pub struct FuelRaw {
    pub internal: f64,
    pub external: f64,
}

fn num(v: &Value, key: &str) -> Option<f64> {
    v.get(key)?.as_f64()
}

fn parse(payload: &str) -> Option<Value> {
    serde_json::from_str(payload).ok()
}

pub fn parse_self_data(payload: &str) -> Option<OwnShip> {
    let v = parse(payload)?;
    let pos = v.get("Position")?;
    let lla = v.get("LatLongAlt")?;
    Some(OwnShip {
        x: num(pos, "x")?,
        z: num(pos, "z")?,
        alt_m: num(lla, "Alt")?,
        heading_rad: num(&v, "Heading")?,
        lat: num(lla, "Lat")?,
        lon: num(lla, "Long")?,
    })
}

fn world_point(v: &Value) -> Option<(f64, f64, f64)> {
    let p = v.get("world_point")?;
    Some((num(p, "x")?, num(p, "y")?, num(p, "z")?))
}

pub fn parse_route(payload: &str) -> Option<Route> {
    let v = parse(payload)?;
    let points = v
        .get("route")?
        .as_array()?
        .iter()
        .map(world_point)
        .collect::<Option<Vec<_>>>()?;
    let current = v
        .get("goto_point")
        .and_then(world_point)
        .and_then(|g| points.iter().position(|p| *p == g));
    Some(Route {
        waypoints: points
            .into_iter()
            .map(|(x, y, z)| Waypoint { x, z, alt_m: y })
            .collect(),
        current,
    })
}

pub fn parse_bullseye(payload: &str) -> Option<Point> {
    let v = parse(payload)?;
    Some(Point {
        x: num(&v, "x")?,
        z: num(&v, "y")?,
    })
}

pub fn parse_fuel_state(payload: &str) -> Option<FuelRaw> {
    let v = parse(payload)?;
    Some(FuelRaw {
        internal: num(&v, "fuel_internal")?,
        external: num(&v, "fuel_external").unwrap_or(0.0),
    })
}

pub fn parse_mission_seconds(payload: &str) -> Option<f64> {
    num(&parse(payload)?, "secondsSinceStart")
}

/// For `Aircraft`, `Terrain` and `Mission`.
pub fn parse_json_string(payload: &str) -> Option<String> {
    serde_json::from_str(payload).ok()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    #[allow(clippy::approx_constant)] // 1.5708 is the recorded fixture
    fn self_data() {
        let p = r#"{"Position":{"x":100.5,"y":2000,"z":-50},"LatLongAlt":{"Lat":41.6,"Long":41.6,"Alt":2000},"Heading":1.5708}"#;
        assert_eq!(
            parse_self_data(p),
            Some(OwnShip {
                x: 100.5,
                z: -50.0,
                alt_m: 2000.0,
                heading_rad: 1.5708,
                lat: 41.6,
                lon: 41.6
            })
        );
        assert_eq!(parse_self_data("null"), None);
        assert_eq!(parse_self_data("{}"), None);
    }

    #[test]
    fn route() {
        let p = r#"{"goto_point":{"world_point":{"x":2,"y":0,"z":2}},"route":[{"world_point":{"x":1,"y":100,"z":1}},{"world_point":{"x":2,"y":0,"z":2}}]}"#;
        let r = parse_route(p).unwrap();
        assert_eq!(r.waypoints.len(), 2);
        assert_eq!(r.waypoints[0].alt_m, 100.0);
        assert_eq!(r.current, Some(1));
        let p = r#"{"route":[{"world_point":{"x":1,"y":100,"z":1}}]}"#;
        assert_eq!(parse_route(p).unwrap().current, None);
    }

    #[test]
    fn small_payloads() {
        assert_eq!(
            parse_bullseye(r#"{"x":10,"y":20}"#),
            Some(Point { x: 10.0, z: 20.0 })
        );
        assert_eq!(
            parse_fuel_state(r#"{"fuel_internal":1200.5}"#),
            Some(FuelRaw {
                internal: 1200.5,
                external: 0.0
            })
        );
        assert_eq!(
            parse_mission_seconds(r#"{"secondsSinceStart":12.5}"#),
            Some(12.5)
        );
        assert_eq!(
            parse_json_string(r#""F-16C_50""#),
            Some("F-16C_50".to_string())
        );
    }
}

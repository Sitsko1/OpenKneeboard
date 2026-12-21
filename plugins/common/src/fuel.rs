//! Fuel quantities as DCS reports them differ per aircraft.

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum FuelUnits {
    Kilograms,
    Pounds,
    Fraction { capacity_kg: f64 },
}

/// Aircraft name (as in `Aircraft`) to units. Filled from recorded values.
pub const FUEL_UNITS: &[(&str, FuelUnits)] = &[];

const KG_PER_LB: f64 = 0.45359237;

/// `None` for an aircraft that isn't in `FUEL_UNITS`.
pub fn to_kg(aircraft: &str, raw: f64) -> Option<f64> {
    let (_, units) = FUEL_UNITS.iter().find(|(name, _)| *name == aircraft)?;
    Some(match units {
        FuelUnits::Kilograms => raw,
        FuelUnits::Pounds => raw * KG_PER_LB,
        FuelUnits::Fraction { capacity_kg } => raw * capacity_kg,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn unknown_aircraft() {
        assert_eq!(to_kg("NoSuchAircraft", 1.0), None);
    }
}

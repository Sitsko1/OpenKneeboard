// Converts SI values (m, m/s, kg) to the user's display units.
const M_PER = { nm: 1852, km: 1000, mi: 1609.344, ft: 0.3048, m: 1 };
const MPS_PER = { kt: 0.514444, kmh: 1 / 3.6, mph: 0.44704 };
const KG_PER = { lb: 0.45359237, kg: 1 };

let units = { distance: "nm", altitude: "ft", speed: "kt", fuel: "lb" };

export async function initUnits(onChange) {
  // Subscribe first, so a change during the await isn't lost.
  OpenKneeboard.addEventListener("unitsChanged", (ev) => {
    units = ev.detail;
    onChange?.(units);
  });
  units = await OpenKneeboard.GetUnits();
  onChange?.(units);
  return units;
}

export const distance = (m) => ({ value: m / M_PER[units.distance], unit: units.distance });
export const altitude = (m) => ({ value: m / M_PER[units.altitude], unit: units.altitude });
export const speed = (mps) => ({ value: mps / MPS_PER[units.speed], unit: units.speed });
export const fuel = (kg) => ({ value: kg / KG_PER[units.fuel], unit: units.fuel });
// Inverse of fuel(), for input fields.
export const fuelToKg = (value) => value * KG_PER[units.fuel];

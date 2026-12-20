// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/UnitsSettings.hpp>

#include <OpenKneeboard/json.hpp>

namespace OpenKneeboard {

// Unknown strings map to the first entry (the default) of each enum.
NLOHMANN_JSON_SERIALIZE_ENUM(
  DistanceUnit,
  {
    {DistanceUnit::NauticalMiles, "nm"},
    {DistanceUnit::Kilometers, "km"},
    {DistanceUnit::StatuteMiles, "mi"},
  })
NLOHMANN_JSON_SERIALIZE_ENUM(
  AltitudeUnit,
  {
    {AltitudeUnit::Feet, "ft"},
    {AltitudeUnit::Meters, "m"},
  })
NLOHMANN_JSON_SERIALIZE_ENUM(
  SpeedUnit,
  {
    {SpeedUnit::Knots, "kt"},
    {SpeedUnit::KilometersPerHour, "kmh"},
    {SpeedUnit::MilesPerHour, "mph"},
  })
NLOHMANN_JSON_SERIALIZE_ENUM(
  FuelUnit,
  {
    {FuelUnit::Pounds, "lb"},
    {FuelUnit::Kilograms, "kg"},
  })

OPENKNEEBOARD_DEFINE_SPARSE_JSON(
  UnitsSettings,
  mDistance,
  mAltitude,
  mSpeed,
  mFuel)

nlohmann::json ToJSAPI(const UnitsSettings& v) {
  return {
    {"distance", v.mDistance},
    {"altitude", v.mAltitude},
    {"speed", v.mSpeed},
    {"fuel", v.mFuel},
  };
}

}// namespace OpenKneeboard

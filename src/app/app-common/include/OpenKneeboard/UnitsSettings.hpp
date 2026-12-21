// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <OpenKneeboard/json_fwd.hpp>

namespace OpenKneeboard {

enum class DistanceUnit { NauticalMiles, Kilometers, StatuteMiles };
enum class AltitudeUnit { Feet, Meters };
enum class SpeedUnit { Knots, KilometersPerHour, MilesPerHour };
enum class FuelUnit { Pounds, Kilograms };

/// App-wide display units; back ends send SI, pages convert.
struct UnitsSettings final {
  DistanceUnit mDistance {DistanceUnit::NauticalMiles};
  AltitudeUnit mAltitude {AltitudeUnit::Feet};
  SpeedUnit mSpeed {SpeedUnit::Knots};
  FuelUnit mFuel {FuelUnit::Pounds};

  bool operator==(const UnitsSettings&) const noexcept = default;
};

OPENKNEEBOARD_DECLARE_SPARSE_JSON(UnitsSettings);

/// Shape exposed to pages; unlike the settings JSON, always has all keys.
nlohmann::json ToJSAPI(const UnitsSettings&);

}// namespace OpenKneeboard

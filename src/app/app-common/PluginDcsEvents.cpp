// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/PluginDcsEvents.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>

using namespace std::string_view_literals;

namespace OpenKneeboard {

namespace {
constexpr std::string_view Prefix {"dcs/"};

// Never InstallPath or SavedGamesPath.
constexpr std::array Forwarded {
  "Aircraft"sv,
  "Terrain"sv,
  "SelfData"sv,
  "Bullseye"sv,
  "Origin"sv,
  "Mission"sv,
  "MissionTime"sv,
  "SimulationStart"sv,
  "Message"sv,
  "FuelState"sv,
  "Route"sv,
};

// DCS strings are not guaranteed to be UTF-8; replace invalid bytes rather
// than throwing.
std::string ToJsonString(std::string_view value) {
  return nlohmann::json(std::string {value})
    .dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}
}// namespace

std::optional<PluginDcsEvent> ToPluginDcsEvent(
  std::string_view apiName,
  std::string_view value) {
  if (!apiName.starts_with(Prefix)) {
    return std::nullopt;
  }
  const auto name = apiName.substr(Prefix.size());
  if (std::ranges::find(Forwarded, name) == Forwarded.end()) {
    return std::nullopt;
  }

  // Plain strings become JSON strings; everything else is already JSON.
  if (name == "Mission") {
    // File name only: the full path leaks the user's profile directory.
    value = value.substr(value.find_last_of("\\/") + 1);
    return PluginDcsEvent {std::string {name}, ToJsonString(value)};
  }
  if (name == "Aircraft" || name == "Terrain") {
    return PluginDcsEvent {std::string {name}, ToJsonString(value)};
  }
  return PluginDcsEvent {std::string {name}, std::string {value}};
}

void PluginDcsEventCache::Remember(const PluginDcsEvent& event) {
  if (event.mName == "Message") {
    return;
  }
  const auto it =
    std::ranges::find(mEvents, event.mName, &PluginDcsEvent::mName);
  if (it == mEvents.end()) {
    mEvents.push_back(event);
  } else {
    it->mPayload = event.mPayload;
  }
}

std::vector<PluginDcsEvent> PluginDcsEventCache::Snapshot() const {
  return mEvents;
}

void PluginDcsEventCache::Clear() { mEvents.clear(); }

// ponytail: Snapshot() already keeps first-seen order with the latest payload;
// kept as its own seam so the replay contract is pinned by a test.
std::vector<PluginDcsEvent> StartupEvents(const PluginDcsEventCache& cache) {
  return cache.Snapshot();
}

}// namespace OpenKneeboard

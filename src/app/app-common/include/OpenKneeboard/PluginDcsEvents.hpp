// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <compare>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace OpenKneeboard {

// An event as delivered to a plugin: name without the "dcs/" prefix, payload
// always valid JSON.
struct PluginDcsEvent {
  std::string mName;
  std::string mPayload;

  auto operator<=>(const PluginDcsEvent&) const = default;
};

// `apiName` is the full APIEvent name, e.g. "dcs/SelfData".
// Returns nullopt if the event is not forwarded to plugins.
std::optional<PluginDcsEvent> ToPluginDcsEvent(
  std::string_view apiName,
  std::string_view value);

// Latest event per name, so a plugin started mid-mission can be caught up.
class PluginDcsEventCache {
 public:
  void Remember(const PluginDcsEvent&);// ignores Message
  std::vector<PluginDcsEvent> Snapshot() const;// first-seen order
  void Clear();

 private:
  std::vector<PluginDcsEvent> mEvents;
};

// What a newly started back end receives before live events: the latest
// payload per name, in first-seen order. Used by PluginRuntime.
std::vector<PluginDcsEvent> StartupEvents(const PluginDcsEventCache&);

}// namespace OpenKneeboard

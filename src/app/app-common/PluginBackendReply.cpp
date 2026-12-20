// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/PluginBackendReply.hpp>

namespace OpenKneeboard {

std::expected<nlohmann::json, std::string> ParseBackendReply(
  std::expected<std::string, std::string> reply) {
  if (!reply) {
    return std::unexpected {std::move(reply.error())};
  }
  auto json =
    nlohmann::json::parse(*reply, nullptr, /*allow_exceptions=*/false);
  if (json.is_discarded()) {
    return std::unexpected {std::string {"plugin returned invalid JSON"}};
  }
  return json;
}

}// namespace OpenKneeboard

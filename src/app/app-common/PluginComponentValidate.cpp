// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/PluginComponentValidate.hpp>

#include <OpenKneeboard/utf8.hpp>

#include <nlohmann/json.hpp>

#ifdef _WIN64
#include <okb_plugin_ffi.h>
#endif

namespace OpenKneeboard {

std::string ValidatePluginComponent(
  [[maybe_unused]] std::span<const uint8_t> wasm,
  [[maybe_unused]] const Plugin::Permissions& permissions) {
#ifdef _WIN64
  const auto permissionsJSON = ToHostPermissionsJSON(permissions).dump();
  okb_plugin_string error {};
  const auto result = okb_plugin_validate(
    wasm.data(),
    wasm.size(),
    permissionsJSON.data(),
    permissionsJSON.size(),
    &error);
  std::string message;
  if (error.data) {
    message.assign(error.data, error.len);
  }
  okb_plugin_string_free(&error);
  if (result != 0 && message.empty()) {
    message = "The plugin host rejected the component";
  }
  return result == 0 ? std::string {} : message;
#else
  return _("Component plugins require a 64-bit build of OpenKneeboard.");
#endif
}

}// namespace OpenKneeboard

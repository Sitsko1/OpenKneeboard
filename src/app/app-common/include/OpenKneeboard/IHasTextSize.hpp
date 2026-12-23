// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <shims/nlohmann/json.hpp>

#include <algorithm>
#include <optional>

namespace OpenKneeboard {

/// Something that draws plain text
struct IHasTextSize {
  static constexpr float MinTextSize = 6.0f;
  static constexpr float MaxTextSize = 30.0f;

  virtual ~IHasTextSize() = default;
  /// Empty for the default size
  virtual std::optional<float> GetTextSize() const = 0;
  virtual void SetTextSize(std::optional<float>) = 0;
  /// False e.g. for a file app that shows a PDF
  virtual bool HasPlainText() const { return true; }
};

/// From an app's settings
inline std::optional<float> LoadTextSize(const nlohmann::json& settings) {
  if (!(settings.contains("FontSize") && settings.at("FontSize").is_number())) {
    return std::nullopt;
  }
  return std::clamp(
    settings.at("FontSize").get<float>(),
    IHasTextSize::MinTextSize,
    IHasTextSize::MaxTextSize);
}

/// Only when set, so that other settings stay as they were
inline void SaveTextSize(
  nlohmann::json& settings,
  const std::optional<float> size) {
  if (size) {
    settings["FontSize"] = *size;
  }
}

}// namespace OpenKneeboard

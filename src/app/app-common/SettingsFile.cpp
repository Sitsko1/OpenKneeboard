// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/SettingsFile.hpp>

#include <OpenKneeboard/dprint.hpp>
#include <OpenKneeboard/scope_exit.hpp>
#include <OpenKneeboard/utf8.hpp>

#include <Windows.h>

#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>

#include <io.h>
#include <stdio.h>

namespace OpenKneeboard {

namespace {

/// Backup software and virus scanners lock a file for a moment
bool Retry(const auto& f) {
  for (int i = 0; i < 10; ++i) {
    if (i) {
      Sleep(50);
    }
    if (f()) {
      return true;
    }
  }
  return false;
}

/// Null if it can't be read
std::optional<std::string> ReadText(const std::filesystem::path& path) {
  std::ifstream f(path);
  if (!f) {
    return std::nullopt;
  }
  std::string ret {std::istreambuf_iterator<char> {f}, {}};
  if (f.bad()) {
    return std::nullopt;
  }
  return ret;
}

}// namespace

bool KeepSettingsFileCopy(const std::filesystem::path& path) {
  const auto text = ReadText(path);
  if (!text) {
    return false;
  }
  for (int i = 1; i < 1000; ++i) {
    auto copy = path;
    copy += (i == 1) ? L".bad" : std::format(L".bad{}", i);
    std::error_code ec;
    if (!std::filesystem::exists(copy, ec) && !ec) {
      if (std::filesystem::copy_file(path, copy, ec)) {
        dprint.Warning("Kept a copy as '{}'", to_utf8(copy));
        return true;
      }
      dprint.Warning(
        "Couldn't keep a copy as '{}': {}", to_utf8(copy), ec.message());
      return false;
    }
    // Loaded again before anything was saved
    if (ReadText(copy) == text) {
      return true;
    }
  }
  return false;
}

SettingsFileState LoadSettingsFile(
  const std::filesystem::path& path,
  const std::function<void(const nlohmann::json&)>& use) {
  using enum SettingsFileState;
  std::error_code ec;
  if (!std::filesystem::exists(path, ec) && !ec) {
    return Missing;
  }

  std::optional<std::string> text;
  if (!Retry([&]() { return (text = ReadText(path)).has_value(); })) {
    dprint.Warning("Couldn't read '{}'", to_utf8(path));
    return Unreadable;
  }

  try {
    // Not `parse()`: that refuses anything after the JSON, which has always
    // been ignored
    nlohmann::json json;
    std::istringstream {*text} >> json;
    use(json);
    return Loaded;
  } catch (const std::exception& e) {
    dprint.Warning("'{}' is damaged: {}", to_utf8(path), e.what());
  }
  return KeepSettingsFileCopy(path) ? Damaged : Unreadable;
}

bool SaveSettingsFile(
  const std::filesystem::path& path,
  const nlohmann::json& value) {
  const auto fail = [&](const std::string_view why) {
    dprint.Warning("Couldn't save '{}': {}", to_utf8(path), why);
    return false;
  };

  std::string text;
  try {
    text = value.dump(2) + "\n";
  } catch (const nlohmann::json::exception& e) {
    return fail(e.what());
  }
  if (ReadText(path) == text) {
    return true;
  }

  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);

  // Never half a file: it only replaces the old one once it's complete
  auto temporary = path;
  temporary += L".tmp";
  const scope_exit cleanup([&]() { std::filesystem::remove(temporary, ec); });
  FILE* f {};
  if (_wfopen_s(&f, temporary.c_str(), L"wt")) {
    return fail("can't create the temporary file");
  }
  const auto isWritten = fwrite(text.data(), 1, text.size(), f) == text.size()
    && fflush(f) == 0 && _commit(_fileno(f)) == 0;
  if (fclose(f) != 0 || !isWritten) {
    return fail("can't write the temporary file");
  }
  if (!Retry([&]() {
        return MoveFileExW(
          temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
      })) {
    return fail(std::format("error {}", GetLastError()));
  }
  return true;
}

}// namespace OpenKneeboard

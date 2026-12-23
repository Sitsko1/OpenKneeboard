// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/KneeboardApps.hpp>
#include <OpenKneeboard/SettingsFile.hpp>
#include <OpenKneeboard/ViewsSettings.hpp>

#include <Windows.h>

#include <gtest/gtest.h>

#include <fstream>
#include <iterator>

using namespace OpenKneeboard;
using enum SettingsFileState;

namespace {

class SettingsFile : public testing::Test {
 protected:
  void SetUp() override {
    mDirectory = std::filesystem::temp_directory_path()
      / std::format(
                   "OpenKneeboard-SettingsFile_test-{}", GetCurrentProcessId());
    std::filesystem::remove_all(mDirectory);
    std::filesystem::create_directories(mDirectory);
    mFile = mDirectory / "Test.json";
  }
  void TearDown() override { std::filesystem::remove_all(mDirectory); }

  static void Write(const std::filesystem::path& path, std::string_view text) {
    std::ofstream(path) << text;
  }
  static std::string Read(const std::filesystem::path& path) {
    std::ifstream f(path);
    return {std::istreambuf_iterator<char> {f}, {}};
  }
  /// The names of all files, sorted
  std::string Files() const {
    std::set<std::string> names;
    for (const auto& it: std::filesystem::directory_iterator(mDirectory)) {
      names.insert(it.path().filename().string());
    }
    std::string ret;
    for (const auto& it: names) {
      ret += it + " ";
    }
    return ret;
  }
  template <class T>
  SettingsFileState Load(T& out) const {
    return LoadSettingsFile(
      mFile, [&](const nlohmann::json& j) { out = j.get<T>(); });
  }

  std::filesystem::path mDirectory;
  std::filesystem::path mFile;
};

}// namespace

TEST_F(SettingsFile, SavesAndLoads) {
  nlohmann::json out;
  EXPECT_EQ(Load(out), Missing);
  const nlohmann::json value {{"A", 1}};
  EXPECT_TRUE(SaveSettingsFile(mFile, value));
  EXPECT_EQ(Load(out), Loaded);
  EXPECT_EQ(out, value);
  EXPECT_EQ(Files(), "Test.json ");
}

TEST_F(SettingsFile, InvalidGuidInKneeboardApps) {
  const std::string text {
    R"({"Kneeboards":[{"ID":"nonsense","Apps":[]}],"RemovedApps":[{"a":1}]})"};
  Write(mFile, text);
  KneeboardAppsSettings out;
  EXPECT_EQ(Load(out), Damaged);
  EXPECT_EQ(out, KneeboardAppsSettings {});
  EXPECT_EQ(Read(mDirectory / "Test.json.bad"), text);
}

TEST_F(SettingsFile, InvalidGuidInViews) {
  const std::string text {R"({"Views":[{"Guid":"nonsense","Name":"Mine"}]})"};
  Write(mFile, text);
  ViewsSettings out;
  EXPECT_EQ(Load(out), Damaged);
  EXPECT_EQ(Read(mDirectory / "Test.json.bad"), text);
}

TEST_F(SettingsFile, CutOffJSON) {
  Write(mFile, R"({"Views":[{"Name":"Mi)");
  nlohmann::json out;
  EXPECT_EQ(Load(out), Damaged);
  EXPECT_TRUE(out.is_null());
  EXPECT_EQ(Read(mDirectory / "Test.json.bad"), R"({"Views":[{"Name":"Mi)");
  // The damaged one can be replaced now
  EXPECT_TRUE(SaveSettingsFile(mFile, {{"A", 1}}));
  EXPECT_EQ(Load(out), Loaded);
  EXPECT_EQ(Files(), "Test.json Test.json.bad ");
}

TEST_F(SettingsFile, AKeptCopyIsNotOverwritten) {
  nlohmann::json out;
  Write(mFile, "{first");
  EXPECT_EQ(Load(out), Damaged);
  // Loading again doesn't make more copies
  EXPECT_EQ(Load(out), Damaged);
  EXPECT_EQ(Files(), "Test.json Test.json.bad ");
  Write(mFile, "{second");
  EXPECT_EQ(Load(out), Damaged);
  EXPECT_EQ(Load(out), Damaged);
  EXPECT_EQ(Files(), "Test.json Test.json.bad Test.json.bad2 ");
  EXPECT_EQ(Read(mDirectory / "Test.json.bad"), "{first");
  EXPECT_EQ(Read(mDirectory / "Test.json.bad2"), "{second");
}

TEST_F(SettingsFile, ALockedFileIsNotDamaged) {
  const std::string text {"{\"A\": 1}"};
  Write(mFile, text);
  const auto lock = CreateFileW(
    mFile.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
  ASSERT_NE(lock, INVALID_HANDLE_VALUE);
  nlohmann::json out;
  EXPECT_EQ(Load(out), Unreadable);
  EXPECT_FALSE(SaveSettingsFile(mFile, {{"B", 2}}));
  CloseHandle(lock);
  EXPECT_EQ(Read(mFile), text);
  EXPECT_EQ(Files(), "Test.json ");
}

TEST_F(SettingsFile, AFailedWriteKeepsTheOldFile) {
  ASSERT_TRUE(SaveSettingsFile(mFile, {{"A", 1}}));
  const auto before = Read(mFile);
  // Not UTF-8
  EXPECT_FALSE(SaveSettingsFile(mFile, {{"A", "\xff"}}));
  // No place for the temporary file
  std::filesystem::create_directory(mDirectory / "Test.json.tmp");
  EXPECT_FALSE(SaveSettingsFile(mFile, {{"A", 2}}));
  EXPECT_EQ(Read(mFile), before);
}

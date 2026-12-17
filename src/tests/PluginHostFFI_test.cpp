// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include <okb_plugin_ffi.h>

using namespace std::chrono_literals;

namespace {

// What the callbacks saw; filled on the plugin's threads.
struct Events {
  std::mutex mMutex;
  std::condition_variable mChanged;
  std::optional<std::pair<bool, std::string>> mReply;
  std::optional<int32_t> mStopped;
};

void OnPageReply(
  void* context,
  uint64_t /*request*/,
  bool ok,
  const char* text,
  size_t len) {
  auto& events = *static_cast<Events*>(context);
  std::unique_lock lock(events.mMutex);
  events.mReply.emplace(ok, std::string(text, len));
  events.mChanged.notify_all();
}

void OnStopped(void* context, int32_t reason, const char*, size_t) {
  auto& events = *static_cast<Events*>(context);
  std::unique_lock lock(events.mMutex);
  events.mStopped = reason;
  events.mChanged.notify_all();
}

}// namespace

TEST(PluginHostFFI, ValidateRejectsGarbage) {
  std::vector<uint8_t> garbage(256);
  std::mt19937 rng(42);
  for (auto& byte: garbage) {
    byte = static_cast<uint8_t>(rng());
  }
  constexpr std::string_view permissions {"{}"};
  okb_plugin_string error {};
  EXPECT_NE(
    okb_plugin_validate(
      garbage.data(),
      garbage.size(),
      permissions.data(),
      permissions.size(),
      &error),
    OKB_PLUGIN_OK);
  EXPECT_GT(error.len, 0);
  okb_plugin_string_free(&error);
  EXPECT_EQ(error.data, nullptr);
}

TEST(PluginHostFFI, StartEchoStop) {
  auto host = okb_plugin_host_create();
  ASSERT_NE(host, nullptr);

  constexpr std::string_view id {"test"};
  constexpr std::string_view wasm {OKB_TEST_GUEST_MINIMAL};
  constexpr std::string_view permissions {R"({"UITab":true})"};
  const okb_plugin_spec spec {
    .id = id.data(),
    .id_len = id.size(),
    .wasm_path = wasm.data(),
    .wasm_path_len = wasm.size(),
    .permissions_json = permissions.data(),
    .permissions_json_len = permissions.size(),
  };
  Events events;
  const okb_plugin_callbacks callbacks {
    .context = &events,
    .page_reply = &OnPageReply,
    .stopped = &OnStopped,
  };
  okb_plugin_string error {};
  auto plugin = okb_plugin_start(host, &spec, &callbacks, &error);
  ASSERT_NE(plugin, nullptr) << std::string_view(error.data, error.len);

  constexpr std::string_view message {"echo:hi"};
  ASSERT_EQ(
    okb_plugin_page_message(plugin, 1, 1, message.data(), message.size()),
    OKB_PLUGIN_OK);
  {
    std::unique_lock lock(events.mMutex);
    ASSERT_TRUE(events.mChanged.wait_for(
      lock, 2s, [&] { return events.mReply.has_value(); }));
    EXPECT_EQ(*events.mReply, std::make_pair(true, std::string("hi")));
  }

  okb_plugin_stop(plugin);
  {
    std::unique_lock lock(events.mMutex);
    EXPECT_EQ(events.mStopped, OKB_PLUGIN_STOP_REQUESTED);
  }
  okb_plugin_host_destroy(host);
}

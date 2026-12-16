// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.

// Fault injection: a dead or late OpenKneeboard app must never stall the
// game's GPU queue. Each test feeds the Rust layer a frame whose fence never
// signals.

#include "OpenXRLayerHarness.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <set>
#include <string_view>
#include <thread>
#include <utility>

using namespace OpenKneeboard;
using namespace OpenKneeboard::Tests;

namespace {

const std::filesystem::path RustLayer {OKB_TEST_RUST_LAYER_DLL};

// The APIs whose layer no longer waits on an unsignaled fence; the tests for
// any other API skip until the fix for it lands and adds it here.
const std::set<HarnessGraphicsApi> kEnabledApis {
  HarnessGraphicsApi::D3D11,
  HarnessGraphicsApi::D3D12,
  HarnessGraphicsApi::Vulkan};

// Runs the harness on a worker thread. On timeout, reports HANG and exits the
// process, because a thread stuck in a GPU wait cannot be cancelled.
std::vector<RecordedFrame> RunHarnessWithWatchdog(
  const std::filesystem::path& layer,
  const HarnessScript& script,
  std::chrono::seconds timeout) {
  std::packaged_task<std::vector<RecordedFrame>()> task {
    [&] { return RunHarness(layer, script); }};
  auto future = task.get_future();
  std::thread worker {std::move(task)};
  if (future.wait_for(timeout) == std::future_status::timeout) {
    const auto* test = ::testing::UnitTest::GetInstance()->current_test_info();
    std::fprintf(
      stderr,
      "HANG: %s.%s (no result after %lld s)\n",
      test->test_suite_name(),
      test->name(),
      static_cast<long long>(timeout.count()));
    ADD_FAILURE() << "HANG: the layer stalled on an unsignaled fence";
    std::fflush(stderr);
    std::fflush(stdout);
    std::_Exit(1);
  }
  worker.join();
  return future.get();
}

const char* RequireVariable(HarnessGraphicsApi api) {
  switch (api) {
    case HarnessGraphicsApi::D3D11:
      return "OKB_REQUIRE_D3D11_HARNESS";
    case HarnessGraphicsApi::D3D12:
      return "OKB_REQUIRE_D3D12_HARNESS";
    case HarnessGraphicsApi::Vulkan:
      return "OKB_REQUIRE_VULKAN_HARNESS";
  }
  std::unreachable();
}

bool HarnessRequired(HarnessGraphicsApi api) {
  const auto* value = std::getenv(RequireVariable(api));
  return value && std::string_view {value} == "1";
}

const char* ApiName(HarnessGraphicsApi api) {
  switch (api) {
    case HarnessGraphicsApi::D3D11:
      return "D3D11";
    case HarnessGraphicsApi::D3D12:
      return "D3D12";
    case HarnessGraphicsApi::Vulkan:
      return "Vulkan";
  }
  std::unreachable();
}

#define REQUIRE_ISOLATION_HARNESS(api) \
  if (!kEnabledApis.contains(api)) { \
    GTEST_SKIP() << ApiName(api) << ": layer not yet hardened"; \
  } \
  if (!HarnessSupported(api)) { \
    if (HarnessRequired(api)) { \
      FAIL() << HarnessSkipMessage(api) << ", and " << RequireVariable(api) \
             << "=1"; \
    } \
    GTEST_SKIP() << HarnessSkipMessage(api); \
  } \
  if (HarnessOpenKneeboardRunning()) { \
    if (HarnessRequired(api)) { \
      FAIL() << HarnessOpenKneeboardRunningMessage << " (" \
             << RequireVariable(api) << "=1)"; \
    } \
    GTEST_SKIP() << HarnessOpenKneeboardRunningMessage; \
  }

HarnessStep GoodStep(const HarnessScript& script, bool signalFence = true) {
  SHM::LayerConfig layer {.mLayerID = 1, .mVREnabled = true};
  layer.mVR.mPhysicalSize = {0.15f, 0.25f};
  layer.mVR.mLocationOnTexture = {{0, 0}, {512, 768}};
  return {
    .mConfig = {.mTextureSize = script.mSourceTextureSize},
    .mLayers = {layer},
    .mSignalFence = signalFence,
  };
}

}// namespace

class RustLayerIsolation : public ::testing::TestWithParam<HarnessGraphicsApi> {
};

INSTANTIATE_TEST_SUITE_P(
  Apis,
  RustLayerIsolation,
  ::testing::Values(
    HarnessGraphicsApi::D3D11,
    HarnessGraphicsApi::D3D12,
    HarnessGraphicsApi::Vulkan),
  [](const auto& info) { return std::string {ApiName(info.param)}; });

TEST_P(RustLayerIsolation, UnsignaledFenceDoesNotStall) {
  REQUIRE_ISOLATION_HARNESS(GetParam());
  HarnessScript script {.mGraphicsApi = GetParam()};
  script.mSteps = {GoodStep(script), GoodStep(script, false), GoodStep(script)};

  const auto frames =
    RunHarnessWithWatchdog(RustLayer, script, std::chrono::seconds {10});
  ASSERT_EQ(frames.size(), 3u);
  EXPECT_EQ(frames[0].mQuads.size(), 1u);
  // The kneeboard stays up on the last good frame.
  EXPECT_EQ(frames[1].mQuads.size(), 1u);
  // A real signaled fence after the fault recovers.
  EXPECT_EQ(frames[2].mQuads.size(), 1u);
}

TEST_P(RustLayerIsolation, UnsignaledFirstFrameForwards) {
  REQUIRE_ISOLATION_HARNESS(GetParam());
  HarnessScript script {.mGraphicsApi = GetParam()};
  script.mSteps = {GoodStep(script, false)};

  const auto frames =
    RunHarnessWithWatchdog(RustLayer, script, std::chrono::seconds {10});
  ASSERT_EQ(frames.size(), 1);
  EXPECT_TRUE(frames[0].mGameLayersForwardedUnchanged);
  EXPECT_TRUE(frames[0].mQuads.empty());
}

TEST_P(RustLayerIsolation, StaleHeartbeatForwards) {
  REQUIRE_ISOLATION_HARNESS(GetParam());
  HarnessScript script {.mGraphicsApi = GetParam()};
  script.mSteps = {
    GoodStep(script),
    {.mFeederSilence = std::chrono::milliseconds {2500}},
    GoodStep(script)};

  const auto frames =
    RunHarnessWithWatchdog(RustLayer, script, std::chrono::seconds {15});
  ASSERT_EQ(frames.size(), 3u);
  EXPECT_EQ(frames[0].mQuads.size(), 1u);
  // The app stopped feeding: the game's frame goes through unchanged.
  EXPECT_TRUE(frames[1].mGameLayersForwardedUnchanged);
  EXPECT_TRUE(frames[1].mQuads.empty());
  // The feeder is back.
  EXPECT_EQ(frames[2].mQuads.size(), 1u);
}

TEST_P(RustLayerIsolation, HeartbeatKeepsKneeboard) {
  REQUIRE_ISOLATION_HARNESS(GetParam());
  HarnessScript script {.mGraphicsApi = GetParam()};
  script.mSteps = {
    GoodStep(script),
    {.mFeederSilence = std::chrono::milliseconds {2500},
     .mHeartbeatDuringSilence = true}};

  const auto frames =
    RunHarnessWithWatchdog(RustLayer, script, std::chrono::seconds {15});
  ASSERT_EQ(frames.size(), 2u);
  EXPECT_EQ(frames[1].mQuads.size(), 1u);
}

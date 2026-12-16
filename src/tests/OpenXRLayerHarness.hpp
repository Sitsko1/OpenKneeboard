// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

// Loads an OpenXR API layer DLL against a fake OpenXR runtime (a D3D11, D3D12
// or Vulkan session) and an in-process D3D11 SHM feeder, and records what the
// layer submits to the runtime on every xrEndFrame.

#include <OpenKneeboard/Pixels.hpp>
#include <OpenKneeboard/SHM.hpp>

#include <openxr/openxr.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <dxgiformat.h>

namespace OpenKneeboard::Tests {

// The graphics API of the fake runtime's session; the feeder is always D3D11.
enum class HarnessGraphicsApi { D3D11, D3D12, Vulkan };

struct HarnessStep {
  SHM::Config mConfig;
  std::vector<SHM::LayerConfig> mLayers;// empty + mDetach = writer detached
  bool mDetach {false};
  XrPosef mHmdPose {.orientation = {0, 0, 0, 1}};
  // The layer caches the HMD pose by display time, starting at 0; unset means
  // step index + 1, so every step gets a fresh pose.
  std::optional<XrTime> mDisplayTime;
  uint32_t mGameLayerCount {1};
  // false: publish the frame but never signal its fence, as an app that died
  // or is late with its GPU work would.
  bool mSignalFence {true};
  // > 0: publish nothing (no frame, no detach), then wait this long before the
  // game's xrEndFrame, as an app that stopped feeding would.
  std::chrono::milliseconds mFeederSilence {0};
  // During the silence, keep the SHM heartbeat alive every 100 ms.
  bool mHeartbeatDuringSilence {false};
};

struct HarnessScript {
  std::string mRuntimeName {"FakeRuntime"};
  uint32_t mMaxLayerCount {16};
  std::vector<int64_t> mSwapchainFormats {
    DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
    DXGI_FORMAT_R8G8B8A8_UNORM_SRGB};
  PixelSize mSourceTextureSize {1024, 1024};
  std::vector<HarnessStep> mSteps;
  HarnessGraphicsApi mGraphicsApi {HarnessGraphicsApi::D3D11};
};

struct RecordedQuad {
  XrPosef mPose;
  XrExtent2Df mSize;
  int mSwapchainOrdinal;// creation order; -1 if unknown
  XrRect2Di mImageRect;
  uint32_t mImageArrayIndex;
  XrCompositionLayerFlags mFlags;
  XrEyeVisibility mEye;
  std::string mSpace;// "LOCAL"/"VIEW"/"OTHER"
};

struct RecordedFrame {
  // The game's layer pointers lead the forwarded list, and the forwarded
  // XrFrameEndInfo keeps the game's type, next, displayTime and
  // environmentBlendMode.
  bool mGameLayersForwardedUnchanged;
  // The forwarded `layers` pointer is the game's own pointer (pass-through).
  bool mGameLayersPointerForwarded;
  uint32_t mLayerCount;
  std::vector<RecordedQuad> mQuads;
  // The image released this frame; BGRA/RGBA as created, tightly packed.
  std::vector<uint8_t> mSwapchainPixels;
  uint32_t mSwapchainWidth {};// 0 if no image was released this frame
  int64_t mSwapchainFormat {};// of the released image's swapchain; 0 if none
  // Before each step the harness writes the sentinel
  // ActiveInGameViewSentinel(step index), so "not set" differs from "set to 0".
  uint64_t mActiveInGameViewID;
};

// The layer's xrCreateSwapchain/xrDestroySwapchain calls, in order.
struct SwapchainEvent {
  bool mCreated;// else destroyed
  int mOrdinal;// the swapchain's creation order
  size_t mFrameCount;// frames recorded before the call
  bool operator==(const SwapchainEvent&) const = default;
};

constexpr uint64_t ActiveInGameViewSentinel(size_t stepIndex) {
  return 0x5E00'0000 + stepIndex;
}

// D3D11: false if no D3D11 adapter (hardware, then WARP) can create and reopen
// a shared NT-handle BGRA8 texture and a shared fence.
// D3D12: also false if a D3D12 device on that adapter cannot open them.
// Vulkan: also false if no Vulkan device on that adapter can import them
// (D3D11_TEXTURE_BIT, D3D11_FENCE_BIT) or lacks the required extensions below.
// Callers skip with HarnessSkipMessage(api).
bool HarnessSupported(HarnessGraphicsApi = HarnessGraphicsApi::D3D11);
std::string HarnessSkipMessage(HarnessGraphicsApi);
// True if a locally built OpenKneeboard is already feeding the SHM the layers
// read (the SHM name includes the full version, so only a local build
// collides). Its frames would replace the harness feeder's, so callers must
// not run the harness then; check before RunHarness creates its own writer.
bool HarnessOpenKneeboardRunning();
inline constexpr char HarnessOpenKneeboardRunningMessage[] =
  "OpenKneeboard appears to be running; close it to run the layer harness";
// e.g. "WARP: Microsoft Basic Render Driver"; empty if unsupported.
std::string HarnessAdapterDescription();

// What the layers add to the game's Vulkan create infos: the C++
// SpriteBatch and SHM::Vulkan::Reader REQUIRED_{INSTANCE,DEVICE}_EXTENSIONS.
const std::vector<std::string>& HarnessVulkanRequiredInstanceExtensions();
const std::vector<std::string>& HarnessVulkanRequiredDeviceExtensions();

// The extensions the fake runtime's xrCreateVulkan{Instance,Device}KHR passed
// to vkCreateInstance/vkCreateDevice, i.e. the game's plus the layer's.
struct HarnessVulkanExtensions {
  std::vector<std::string> mInstance;
  std::vector<std::string> mDevice;
};

// The fake runtime fails the run if the layer destroys a swapchain after
// xrDestroySession, or one it never created.
//
// Vulkan: the game creates its VkInstance and VkDevice through the layer's
// xrCreateVulkan{Instance,Device}KHR. Both layers keep that state until their
// DLL unloads, and a second xrCreateVulkanInstanceKHR terminates the process,
// so a run fails if the same layer DLL ran a Vulkan session in this process
// and is still loaded. Each Vulkan case drives a layer's Vulkan hooks at most
// once, and ctest runs each case in its own process (gtest_discover_tests).
std::vector<RecordedFrame> RunHarness(
  const std::filesystem::path& layerDll,
  const HarnessScript&,
  std::vector<SwapchainEvent>* swapchainEvents = nullptr,
  HarnessVulkanExtensions* vulkanExtensions = nullptr);

}// namespace OpenKneeboard::Tests

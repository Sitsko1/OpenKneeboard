// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.

#include "OpenXRLayerHarness.hpp"

#include <OpenKneeboard/SHM/ActiveConsumers.hpp>

#include <OpenKneeboard/config.hpp>
#include <OpenKneeboard/scope_exit.hpp>

#include <shims/winrt/base.h>

#include <Windows.h>

#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_4.h>

// Loaded from vulkan-1.dll at runtime, as the layers do: no import library.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#define XR_USE_GRAPHICS_API_D3D11
#define XR_USE_GRAPHICS_API_D3D12
#define XR_USE_GRAPHICS_API_VULKAN
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>

#include <loader_interfaces.h>

namespace OpenKneeboard::Tests {

namespace {

void Check(bool ok, std::string_view what) {
  if (!ok) {
    throw std::runtime_error(std::format("OpenXR layer harness: {}", what));
  }
}

void CheckHR(HRESULT hr, std::string_view what) {
  Check(
    SUCCEEDED(hr),
    std::format("{} failed: {:#010x}", what, static_cast<uint32_t>(hr)));
}

void CheckXR(XrResult result, std::string_view what) {
  Check(
    XR_SUCCEEDED(result),
    std::format("{} returned {}", what, static_cast<int>(result)));
}

// XR handles are pointers on 64-bit and uint64_t on 32-bit.
template <class T>
T ToHandle(uint64_t value) {
  return std::bit_cast<T>(value);
}
template <class T>
uint64_t FromHandle(T handle) {
  return std::bit_cast<uint64_t>(handle);
}

///// D3D11 /////

struct Device {
  winrt::com_ptr<ID3D11Device5> mDevice;
  winrt::com_ptr<ID3D11DeviceContext4> mContext;
  uint64_t mLuid {};
  std::string mDescription;
};

std::optional<Device> CreateDevice(D3D_DRIVER_TYPE type) {
  winrt::com_ptr<ID3D11Device> device;
  winrt::com_ptr<ID3D11DeviceContext> context;
  D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_1;
  if (
    FAILED(D3D11CreateDevice(
      nullptr,
      type,
      nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT,
      &level,
      1,
      D3D11_SDK_VERSION,
      device.put(),
      nullptr,
      context.put()))) {
    return std::nullopt;
  }
  Device ret {
    .mDevice = device.try_as<ID3D11Device5>(),
    .mContext = context.try_as<ID3D11DeviceContext4>(),
  };
  if (!(ret.mDevice && ret.mContext)) {
    return std::nullopt;
  }
  winrt::com_ptr<IDXGIAdapter> adapter;
  CheckHR(
    device.as<IDXGIDevice>()->GetAdapter(adapter.put()),
    "IDXGIDevice::GetAdapter");
  DXGI_ADAPTER_DESC desc {};
  CheckHR(adapter->GetDesc(&desc), "IDXGIAdapter::GetDesc");
  ret.mLuid = std::bit_cast<uint64_t>(desc.AdapterLuid);
  std::string name;
  for (const auto c: std::wstring_view {desc.Description}) {
    name += (c < 0x80) ? static_cast<char>(c) : '?';
  }
  ret.mDescription = std::format(
    "{}: {}", type == D3D_DRIVER_TYPE_WARP ? "WARP" : "hardware", name);
  return ret;
}

struct SharedResources {
  winrt::com_ptr<ID3D11Texture2D> mTexture;
  winrt::handle mTextureHandle;
  winrt::com_ptr<ID3D11Fence> mFence;
  winrt::handle mFenceHandle;
};

std::optional<SharedResources> CreateShared(
  const Device& device,
  const PixelSize& size,
  const std::vector<uint8_t>* initialData) {
  const D3D11_TEXTURE2D_DESC desc {
    .Width = size.mWidth,
    .Height = size.mHeight,
    .MipLevels = 1,
    .ArraySize = 1,
    .Format = SHM::SHARED_TEXTURE_PIXEL_FORMAT,
    .SampleDesc = {1, 0},
    .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET,
    .MiscFlags =
      D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE,
  };
  D3D11_SUBRESOURCE_DATA data {};
  if (initialData) {
    data = {initialData->data(), size.mWidth * 4, 0};
  }
  SharedResources ret;
  if (
    FAILED(device.mDevice->CreateTexture2D(
      &desc, initialData ? &data : nullptr, ret.mTexture.put()))) {
    return std::nullopt;
  }
  if (
    FAILED(ret.mTexture.as<IDXGIResource1>()->CreateSharedHandle(
      nullptr, DXGI_SHARED_RESOURCE_READ, nullptr, ret.mTextureHandle.put()))) {
    return std::nullopt;
  }
  if (
    FAILED(device.mDevice->CreateFence(
      0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(ret.mFence.put())))) {
    return std::nullopt;
  }
  if (
    FAILED(ret.mFence->CreateSharedHandle(
      nullptr, GENERIC_ALL, nullptr, ret.mFenceHandle.put()))) {
    return std::nullopt;
  }
  return ret;
}

bool Probe(const Device& device) {
  const auto shared = CreateShared(device, {64, 64}, nullptr);
  if (!shared) {
    return false;
  }
  winrt::com_ptr<ID3D11Texture2D> texture;
  winrt::com_ptr<ID3D11Fence> fence;
  return SUCCEEDED(device.mDevice->OpenSharedResource1(
           shared->mTextureHandle.get(), IID_PPV_ARGS(texture.put())))
    && SUCCEEDED(device.mDevice->OpenSharedFence(
      shared->mFenceHandle.get(), IID_PPV_ARGS(fence.put())));
}

// Hardware adapter, else WARP; nullopt if neither passes the probe.
const std::optional<std::pair<D3D_DRIVER_TYPE, std::string>>& ProbeResult() {
  static const auto sResult =
    []() -> std::optional<std::pair<D3D_DRIVER_TYPE, std::string>> {
    for (const auto type: {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
      const auto device = CreateDevice(type);
      if (device && Probe(*device)) {
        return std::pair {type, device->mDescription};
      }
    }
    return std::nullopt;
  }();
  return sResult;
}

///// D3D12 /////

// On the feeder's adapter, so it is WARP when the feeder is.
winrt::com_ptr<ID3D12Device> CreateDevice12(uint64_t luid) {
  winrt::com_ptr<IDXGIFactory4> factory;
  winrt::com_ptr<IDXGIAdapter> adapter;
  winrt::com_ptr<ID3D12Device> device;
  if (
    FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(factory.put())))
    || FAILED(factory->EnumAdapterByLuid(
      std::bit_cast<LUID>(luid), IID_PPV_ARGS(adapter.put())))
    || FAILED(D3D12CreateDevice(
      adapter.get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(device.put())))) {
    return nullptr;
  }
  return device;
}

struct Device12 {
  winrt::com_ptr<ID3D12Device> mDevice;
  winrt::com_ptr<ID3D12CommandQueue> mQueue;
  winrt::com_ptr<ID3D12CommandAllocator> mAllocator;
  winrt::com_ptr<ID3D12GraphicsCommandList> mList;
  winrt::com_ptr<ID3D12Fence> mFence;
  uint64_t mFenceValue {};
};

Device12 CreateSession12(uint64_t luid) {
  Device12 ret {.mDevice = CreateDevice12(luid)};
  Check(static_cast<bool>(ret.mDevice), "D3D12CreateDevice");
  const D3D12_COMMAND_QUEUE_DESC queueDesc {
    .Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  CheckHR(
    ret.mDevice->CreateCommandQueue(
      &queueDesc, IID_PPV_ARGS(ret.mQueue.put())),
    "CreateCommandQueue");
  CheckHR(
    ret.mDevice->CreateCommandAllocator(
      D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(ret.mAllocator.put())),
    "CreateCommandAllocator");
  CheckHR(
    ret.mDevice->CreateCommandList(
      0,
      D3D12_COMMAND_LIST_TYPE_DIRECT,
      ret.mAllocator.get(),
      nullptr,
      IID_PPV_ARGS(ret.mList.put())),
    "CreateCommandList");
  CheckHR(ret.mList->Close(), "ID3D12GraphicsCommandList::Close");
  CheckHR(
    ret.mDevice->CreateFence(
      0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(ret.mFence.put())),
    "ID3D12Device::CreateFence");
  return ret;
}

// Blocks until everything submitted to the queue so far has run.
bool WaitForQueue(Device12& device) {
  const auto value = ++device.mFenceValue;
  return SUCCEEDED(device.mQueue->Signal(device.mFence.get(), value))
    && SUCCEEDED(device.mFence->SetEventOnCompletion(value, nullptr));
}

bool Probe12(D3D_DRIVER_TYPE type) {
  const auto device = CreateDevice(type);
  if (!device) {
    return false;
  }
  const auto shared = CreateShared(*device, {64, 64}, nullptr);
  const auto device12 = CreateDevice12(device->mLuid);
  if (!(shared && device12)) {
    return false;
  }
  winrt::com_ptr<ID3D12Resource> texture;
  winrt::com_ptr<ID3D12Fence> fence;
  return SUCCEEDED(device12->OpenSharedHandle(
           shared->mTextureHandle.get(), IID_PPV_ARGS(texture.put())))
    && SUCCEEDED(device12->OpenSharedHandle(
      shared->mFenceHandle.get(), IID_PPV_ARGS(fence.put())));
}

bool Probe12Result() {
  static const bool sResult = ProbeResult() && Probe12(ProbeResult()->first);
  return sResult;
}

///// Vulkan /////

void CheckVK(VkResult result, std::string_view what) {
  Check(
    result == VK_SUCCESS,
    std::format("{} returned {}", what, static_cast<int>(result)));
}

// The game's instance gets the KHR extensions from the layer, so the harness
// uses their names and an apiVersion 1.0 instance, as an older engine would.
constexpr VkApplicationInfo VulkanAppInfo {
  .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
  .pApplicationName = "OKBLayerHarness",
  .apiVersion = VK_API_VERSION_1_0,
};

#define OKB_VK_GLOBAL_FNS(X) \
  X(vkCreateInstance) \
  X(vkEnumerateInstanceExtensionProperties)
// Device functions too: the loader's trampolines dispatch them.
#define OKB_VK_INSTANCE_FNS(X) \
  X(vkDestroyInstance) \
  X(vkEnumeratePhysicalDevices) \
  X(vkGetPhysicalDeviceProperties2KHR) \
  X(vkGetPhysicalDeviceQueueFamilyProperties) \
  X(vkGetPhysicalDeviceMemoryProperties) \
  X(vkGetPhysicalDeviceImageFormatProperties2KHR) \
  X(vkGetPhysicalDeviceExternalSemaphorePropertiesKHR) \
  X(vkEnumerateDeviceExtensionProperties) \
  X(vkDestroyDevice) \
  X(vkGetDeviceQueue) \
  X(vkDeviceWaitIdle) \
  X(vkQueueWaitIdle) \
  X(vkQueueSubmit) \
  X(vkCreateImage) \
  X(vkDestroyImage) \
  X(vkGetImageMemoryRequirements) \
  X(vkBindImageMemory) \
  X(vkCreateBuffer) \
  X(vkDestroyBuffer) \
  X(vkGetBufferMemoryRequirements) \
  X(vkBindBufferMemory) \
  X(vkAllocateMemory) \
  X(vkFreeMemory) \
  X(vkMapMemory) \
  X(vkUnmapMemory) \
  X(vkCreateCommandPool) \
  X(vkDestroyCommandPool) \
  X(vkAllocateCommandBuffers) \
  X(vkBeginCommandBuffer) \
  X(vkEndCommandBuffer) \
  X(vkCmdPipelineBarrier) \
  X(vkCmdCopyImageToBuffer)

struct VulkanFns {
  PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr {};
#define X(fn) PFN_##fn fn {};
  OKB_VK_GLOBAL_FNS(X)
  OKB_VK_INSTANCE_FNS(X)
#undef X
};

// VK_NULL_HANDLE loads the global functions. False if any is missing.
bool LoadVulkanFns(VulkanFns& fns, VkInstance instance) {
  // ponytail: never freed; the layers keep vulkan-1.dll loaded too.
  static const auto sGipa = []() -> PFN_vkGetInstanceProcAddr {
    const auto lib = LoadLibraryW(L"vulkan-1.dll");
    return lib ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(
                   GetProcAddress(lib, "vkGetInstanceProcAddr"))
               : nullptr;
  }();
  fns.vkGetInstanceProcAddr = sGipa;
  if (!sGipa) {
    return false;
  }
  bool ok = true;
#define X(fn) \
  fns.fn = reinterpret_cast<PFN_##fn>(sGipa(instance, #fn)); \
  ok = ok && fns.fn;
  if (instance == VK_NULL_HANDLE) {
    OKB_VK_GLOBAL_FNS(X)
  } else {
    OKB_VK_INSTANCE_FNS(X)
  }
#undef X
  return ok;
}

bool HasExtensions(
  const std::vector<VkExtensionProperties>& available,
  const std::vector<std::string>& required) {
  return std::ranges::all_of(required, [&](const auto& name) {
    return std::ranges::any_of(
      available, [&](const auto& it) { return name == it.extensionName; });
  });
}

VkPhysicalDevice FindPhysicalDevice(
  const VulkanFns& fns,
  VkInstance instance,
  uint64_t luid) {
  uint32_t count {};
  fns.vkEnumeratePhysicalDevices(instance, &count, nullptr);
  std::vector<VkPhysicalDevice> devices(count);
  fns.vkEnumeratePhysicalDevices(instance, &count, devices.data());
  for (const auto device: devices) {
    VkPhysicalDeviceIDPropertiesKHR id {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2KHR properties {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2_KHR,
      .pNext = &id,
    };
    fns.vkGetPhysicalDeviceProperties2KHR(device, &properties);
    if (id.deviceLUIDValid && memcmp(id.deviceLUID, &luid, VK_LUID_SIZE) == 0) {
      return device;
    }
  }
  return VK_NULL_HANDLE;
}

std::optional<uint32_t> GraphicsQueueFamily(
  const VulkanFns& fns,
  VkPhysicalDevice device) {
  uint32_t count {};
  fns.vkGetPhysicalDeviceQueueFamilyProperties(device, &count, nullptr);
  std::vector<VkQueueFamilyProperties> families(count);
  fns.vkGetPhysicalDeviceQueueFamilyProperties(
    device, &count, families.data());
  for (uint32_t i = 0; i < count; ++i) {
    if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
      return i;
    }
  }
  return std::nullopt;
}

// ponytail: asks the driver whether the imports work rather than doing them;
// the Vulkan cases fail, not skip, if an import the driver promised fails.
bool ProbeVulkan(uint64_t luid) {
  VulkanFns fns;
  if (!LoadVulkanFns(fns, VK_NULL_HANDLE)) {
    return false;
  }
  uint32_t count {};
  fns.vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
  std::vector<VkExtensionProperties> extensions(count);
  fns.vkEnumerateInstanceExtensionProperties(
    nullptr, &count, extensions.data());
  const auto& instanceExtensions = HarnessVulkanRequiredInstanceExtensions();
  if (!HasExtensions(extensions, instanceExtensions)) {
    return false;
  }
  std::vector<const char*> names;
  for (const auto& name: instanceExtensions) {
    names.push_back(name.c_str());
  }
  const VkInstanceCreateInfo instanceInfo {
    .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
    .pApplicationInfo = &VulkanAppInfo,
    .enabledExtensionCount = static_cast<uint32_t>(names.size()),
    .ppEnabledExtensionNames = names.data(),
  };
  VkInstance instance {};
  if (fns.vkCreateInstance(&instanceInfo, nullptr, &instance) != VK_SUCCESS) {
    return false;
  }
  const scope_exit destroyInstance {[&] {
    if (fns.vkDestroyInstance) {
      fns.vkDestroyInstance(instance, nullptr);
    }
  }};
  if (!LoadVulkanFns(fns, instance)) {
    return false;
  }
  const auto device = FindPhysicalDevice(fns, instance, luid);
  if (!(device && GraphicsQueueFamily(fns, device))) {
    return false;
  }
  fns.vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr);
  extensions.resize(count);
  fns.vkEnumerateDeviceExtensionProperties(
    device, nullptr, &count, extensions.data());
  if (!HasExtensions(extensions, HarnessVulkanRequiredDeviceExtensions())) {
    return false;
  }

  const VkPhysicalDeviceExternalImageFormatInfoKHR externalImage {
    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO_KHR,
    .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT_KHR,
  };
  const VkPhysicalDeviceImageFormatInfo2KHR imageInfo {
    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2_KHR,
    .pNext = &externalImage,
    .format = VK_FORMAT_B8G8R8A8_UNORM,
    .type = VK_IMAGE_TYPE_2D,
    .tiling = VK_IMAGE_TILING_OPTIMAL,
    .usage = VK_IMAGE_USAGE_SAMPLED_BIT,
  };
  VkExternalImageFormatPropertiesKHR externalImageProperties {
    .sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES_KHR};
  VkImageFormatProperties2KHR imageProperties {
    .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2_KHR,
    .pNext = &externalImageProperties,
  };
  if (
    fns.vkGetPhysicalDeviceImageFormatProperties2KHR(
      device, &imageInfo, &imageProperties)
      != VK_SUCCESS
    || !(externalImageProperties.externalMemoryProperties.externalMemoryFeatures
         & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT_KHR)) {
    return false;
  }

  // D3D11 fences are timeline semaphores.
  const VkSemaphoreTypeCreateInfoKHR timeline {
    .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO_KHR,
    .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE_KHR,
  };
  const VkPhysicalDeviceExternalSemaphoreInfoKHR semaphoreInfo {
    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO_KHR,
    .pNext = &timeline,
    .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D11_FENCE_BIT,
  };
  VkExternalSemaphorePropertiesKHR semaphoreProperties {
    .sType = VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES_KHR};
  fns.vkGetPhysicalDeviceExternalSemaphorePropertiesKHR(
    device, &semaphoreInfo, &semaphoreProperties);
  return semaphoreProperties.externalSemaphoreFeatures
    & VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT_KHR;
}

bool ProbeVulkanResult() {
  static const bool sResult = ProbeResult() && [] {
    const auto device = CreateDevice(ProbeResult()->first);
    return device && ProbeVulkan(device->mLuid);
  }();
  return sResult;
}

// The game's Vulkan objects, plus what the fake runtime creates with them.
struct VulkanSession {
  VulkanFns mFns;
  VkInstance mInstance {};
  VkPhysicalDevice mPhysicalDevice {};
  uint32_t mQueueFamily {};
  VkDevice mDevice {};
  VkQueue mQueue {};
  VkPhysicalDeviceMemoryProperties mMemory {};
  VkCommandPool mPool {};
  VkCommandBuffer mCommandBuffer {};
  // The fake runtime's swapchain images and readback buffers.
  std::vector<VkImage> mImages;
  std::vector<VkBuffer> mBuffers;
  std::vector<VkDeviceMemory> mAllocations;
  HarnessVulkanExtensions mExtensions;

  VulkanSession() = default;
  VulkanSession(const VulkanSession&) = delete;
  VulkanSession& operator=(const VulkanSession&) = delete;

  ~VulkanSession() {
    if (mDevice) {
      mFns.vkDeviceWaitIdle(mDevice);
      for (const auto it: mBuffers) {
        mFns.vkDestroyBuffer(mDevice, it, nullptr);
      }
      for (const auto it: mImages) {
        mFns.vkDestroyImage(mDevice, it, nullptr);
      }
      for (const auto it: mAllocations) {
        mFns.vkFreeMemory(mDevice, it, nullptr);
      }
      if (mPool) {
        mFns.vkDestroyCommandPool(mDevice, mPool, nullptr);
      }
      mFns.vkDestroyDevice(mDevice, nullptr);
    }
    if (mInstance) {
      mFns.vkDestroyInstance(mInstance, nullptr);
    }
  }
};

// VK_NULL_HANDLE if no memory type matches; owned by the session.
VkDeviceMemory AllocateVk(
  VulkanSession& vk,
  const VkMemoryRequirements& requirements,
  VkMemoryPropertyFlags flags) {
  for (uint32_t i = 0; i < vk.mMemory.memoryTypeCount; ++i) {
    if (
      !(requirements.memoryTypeBits & (1u << i))
      || (vk.mMemory.memoryTypes[i].propertyFlags & flags) != flags) {
      continue;
    }
    const VkMemoryAllocateInfo info {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = requirements.size,
      .memoryTypeIndex = i,
    };
    VkDeviceMemory memory {};
    if (
      vk.mFns.vkAllocateMemory(vk.mDevice, &info, nullptr, &memory)
      != VK_SUCCESS) {
      return VK_NULL_HANDLE;
    }
    vk.mAllocations.push_back(memory);
    return memory;
  }
  return VK_NULL_HANDLE;
}

// Records into the session's command buffer, submits, and waits for the queue.
template <class F>
bool SubmitVk(VulkanSession& vk, F&& record) {
  const auto& f = vk.mFns;
  const VkCommandBufferBeginInfo begin {
    .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
    .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
  };
  if (f.vkBeginCommandBuffer(vk.mCommandBuffer, &begin) != VK_SUCCESS) {
    return false;
  }
  record(vk.mCommandBuffer);
  const VkSubmitInfo submit {
    .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
    .commandBufferCount = 1,
    .pCommandBuffers = &vk.mCommandBuffer,
  };
  return f.vkEndCommandBuffer(vk.mCommandBuffer) == VK_SUCCESS
    && f.vkQueueSubmit(vk.mQueue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS
    && f.vkQueueWaitIdle(vk.mQueue) == VK_SUCCESS;
}

VkImageMemoryBarrier ImageBarrier(
  VkImage image,
  VkImageLayout from,
  VkImageLayout to,
  VkAccessFlags srcAccess,
  VkAccessFlags dstAccess) {
  return {
    .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
    .srcAccessMask = srcAccess,
    .dstAccessMask = dstAccess,
    .oldLayout = from,
    .newLayout = to,
    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
    .image = image,
    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
  };
}

// The game's side of XR_KHR_vulkan_enable2: creates the instance and the
// device through the layer, on the feeder's adapter.
void CreateVulkanThroughLayer(
  VulkanSession& vk,
  uint64_t luid,
  PFN_xrCreateVulkanInstanceKHR createInstance,
  PFN_xrCreateVulkanDeviceKHR createDevice,
  XrInstance xrInstance,
  XrSystemId systemId,
  const auto& checkLayerCall) {
  const VkInstanceCreateInfo instanceInfo {
    .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
    .pApplicationInfo = &VulkanAppInfo,
  };
  const XrVulkanInstanceCreateInfoKHR xrInstanceInfo {
    .type = XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR,
    .systemId = systemId,
    .pfnGetInstanceProcAddr = vk.mFns.vkGetInstanceProcAddr,
    .vulkanCreateInfo = &instanceInfo,
  };
  VkResult result {};
  checkLayerCall(
    createInstance(xrInstance, &xrInstanceInfo, &vk.mInstance, &result),
    "xrCreateVulkanInstanceKHR");
  CheckVK(result, "xrCreateVulkanInstanceKHR's vkCreateInstance");
  Check(
    LoadVulkanFns(vk.mFns, vk.mInstance), "loading Vulkan instance functions");

  vk.mPhysicalDevice = FindPhysicalDevice(vk.mFns, vk.mInstance, luid);
  Check(
    vk.mPhysicalDevice != VK_NULL_HANDLE,
    "no Vulkan device on the feeder's adapter");
  const auto family = GraphicsQueueFamily(vk.mFns, vk.mPhysicalDevice);
  Check(family.has_value(), "no Vulkan graphics queue family");
  vk.mQueueFamily = *family;
  const float priority = 1;
  const VkDeviceQueueCreateInfo queueInfo {
    .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
    .queueFamilyIndex = vk.mQueueFamily,
    .queueCount = 1,
    .pQueuePriorities = &priority,
  };
  const VkDeviceCreateInfo deviceInfo {
    .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
    .queueCreateInfoCount = 1,
    .pQueueCreateInfos = &queueInfo,
  };
  const XrVulkanDeviceCreateInfoKHR xrDeviceInfo {
    .type = XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR,
    .systemId = systemId,
    .pfnGetInstanceProcAddr = vk.mFns.vkGetInstanceProcAddr,
    .vulkanPhysicalDevice = vk.mPhysicalDevice,
    .vulkanCreateInfo = &deviceInfo,
  };
  checkLayerCall(
    createDevice(xrInstance, &xrDeviceInfo, &vk.mDevice, &result),
    "xrCreateVulkanDeviceKHR");
  CheckVK(result, "xrCreateVulkanDeviceKHR's vkCreateDevice");

  const auto& f = vk.mFns;
  f.vkGetDeviceQueue(vk.mDevice, vk.mQueueFamily, 0, &vk.mQueue);
  f.vkGetPhysicalDeviceMemoryProperties(vk.mPhysicalDevice, &vk.mMemory);
  const VkCommandPoolCreateInfo poolInfo {
    .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
    .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
    .queueFamilyIndex = vk.mQueueFamily,
  };
  CheckVK(
    f.vkCreateCommandPool(vk.mDevice, &poolInfo, nullptr, &vk.mPool),
    "vkCreateCommandPool");
  const VkCommandBufferAllocateInfo bufferInfo {
    .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
    .commandPool = vk.mPool,
    .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
    .commandBufferCount = 1,
  };
  CheckVK(
    f.vkAllocateCommandBuffers(vk.mDevice, &bufferInfo, &vk.mCommandBuffer),
    "vkAllocateCommandBuffers");
}

// texel (x, y) = premultiplied (x % 251, y % 241, (x + y) % 239, 255), as BGRA
std::vector<uint8_t> MakePattern(const PixelSize& size) {
  std::vector<uint8_t> ret(size.mWidth * size.mHeight * 4);
  for (uint32_t y = 0; y < size.mHeight; ++y) {
    for (uint32_t x = 0; x < size.mWidth; ++x) {
      const auto p = &ret[(y * size.mWidth + x) * 4];
      p[0] = static_cast<uint8_t>((x + y) % 239);
      p[1] = static_cast<uint8_t>(y % 241);
      p[2] = static_cast<uint8_t>(x % 251);
      p[3] = 255;
    }
  }
  return ret;
}

DXGI_FORMAT TypelessFormat(int64_t format) {
  switch (format) {
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
      return DXGI_FORMAT_B8G8R8A8_TYPELESS;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
      return DXGI_FORMAT_R8G8B8A8_TYPELESS;
    default:
      return static_cast<DXGI_FORMAT>(format);
  }
}

///// Fake runtime /////

constexpr uint64_t InstanceHandle = 0x1001;
constexpr uint64_t SessionHandle = 0x2001;
constexpr XrSystemId SystemId = 0x3001;
constexpr uint32_t SwapchainImageCount = 3;

struct FakeSwapchain {
  int mOrdinal {};
  int64_t mFormat {};
  uint32_t mWidth {};
  uint32_t mHeight {};
  // D3D11 session
  std::vector<winrt::com_ptr<ID3D11Texture2D>> mImages;
  winrt::com_ptr<ID3D11Texture2D> mStaging;
  // D3D12 session
  std::vector<winrt::com_ptr<ID3D12Resource>> mImages12;
  winrt::com_ptr<ID3D12Resource> mReadback;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT mFootprint {};
  // Vulkan session; owned by the VulkanSession
  std::vector<VkImage> mImagesVk;
  VkBuffer mReadbackVk {};
  VkDeviceMemory mReadbackMemoryVk {};
  uint32_t mNextImage {};
  uint32_t mAcquired {};
};

struct State {
  const HarnessScript& mScript;
  const Device& mDevice;
  Device12* mDevice12 {};// D3D12 session only
  VulkanSession* mVulkan {};// Vulkan session only
  const HarnessStep* mStep {};
  const XrFrameEndInfo* mGameEndInfo {};
  std::vector<const XrCompositionLayerBaseHeader*> mGameLayers;
  std::map<uint64_t, XrReferenceSpaceType> mSpaces;
  std::map<uint64_t, FakeSwapchain> mSwapchains;
  uint64_t mNextHandle {0x10000};
  std::vector<uint8_t> mReleasedPixels;
  uint32_t mReleasedWidth {};
  int64_t mReleasedFormat {};
  std::vector<RecordedFrame> mFrames;
  std::vector<SwapchainEvent> mSwapchainEvents;
  bool mSessionDestroyed {false};
  // The fakes never throw: a C++ exception must not unwind through the layer's
  // frames (UB for the Rust layer). They record the first error here and
  // return an XrResult; the driver rethrows it once the layer call returns.
  std::string mError;
};

// ponytail: one run at a time; the layer under test keeps global state too.
State* gState {nullptr};

namespace Fake {

XrResult Fail(std::string_view what) {
  if (gState->mError.empty()) {
    gState->mError = std::format("OpenXR layer harness: fake runtime: {}", what);
  }
  return XR_ERROR_RUNTIME_FAILURE;
}

FakeSwapchain* FindSwapchain(XrSwapchain swapchain) {
  const auto it = gState->mSwapchains.find(FromHandle(swapchain));
  return it == gState->mSwapchains.end() ? nullptr : &it->second;
}

XRAPI_ATTR XrResult XRAPI_CALL
xrGetInstanceProcAddr(XrInstance, const char* name, PFN_xrVoidFunction*);

XRAPI_ATTR XrResult XRAPI_CALL createApiLayerInstance(
  const XrInstanceCreateInfo*,
  const XrApiLayerCreateInfo*,
  XrInstance* instance) {
  *instance = ToHandle<XrInstance>(InstanceHandle);
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL
xrGetInstanceProperties(XrInstance, XrInstanceProperties* properties) {
  properties->runtimeVersion = XR_MAKE_VERSION(1, 0, 0);
  strncpy_s(
    properties->runtimeName, gState->mScript.mRuntimeName.c_str(), _TRUNCATE);
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL
xrGetSystemProperties(XrInstance, XrSystemId, XrSystemProperties* properties) {
  properties->systemId = SystemId;
  strncpy_s(properties->systemName, "FakeSystem", _TRUNCATE);
  properties->graphicsProperties = {
    .maxSwapchainImageHeight = 4096,
    .maxSwapchainImageWidth = 4096,
    .maxLayerCount = gState->mScript.mMaxLayerCount,
  };
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL
xrCreateSession(XrInstance, const XrSessionCreateInfo*, XrSession* session) {
  *session = ToHandle<XrSession>(SessionHandle);
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL xrDestroySession(XrSession) {
  gState->mSessionDestroyed = true;
  if (const auto vk = gState->mVulkan) {
    const auto result = vk->mFns.vkDeviceWaitIdle(vk->mDevice);
    return result == VK_SUCCESS ? XR_SUCCESS
                                : Fail(std::format(
                                    "xrDestroySession: vkDeviceWaitIdle "
                                    "returned {}",
                                    static_cast<int>(result)));
  }
  const auto d3d12 = gState->mDevice12;
  if (d3d12 && !WaitForQueue(*d3d12)) {
    return Fail("xrDestroySession: waiting for the D3D12 queue");
  }
  const auto removed = d3d12
    ? d3d12->mDevice->GetDeviceRemovedReason()
    : gState->mDevice.mDevice->GetDeviceRemovedReason();
  if (removed != S_OK) {
    return Fail(std::format(
      "xrDestroySession: device removed: {:#010x}",
      static_cast<uint32_t>(removed)));
  }
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL xrDestroyInstance(XrInstance) {
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL xrCreateReferenceSpace(
  XrSession,
  const XrReferenceSpaceCreateInfo* info,
  XrSpace* space) {
  const auto handle = gState->mNextHandle++;
  gState->mSpaces[handle] = info->referenceSpaceType;
  *space = ToHandle<XrSpace>(handle);
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL xrDestroySpace(XrSpace space) {
  return gState->mSpaces.erase(FromHandle(space)) ? XR_SUCCESS
                                                  : XR_ERROR_HANDLE_INVALID;
}

XRAPI_ATTR XrResult XRAPI_CALL
xrLocateSpace(XrSpace, XrSpace, XrTime, XrSpaceLocation* location) {
  if (!gState->mStep) {
    return Fail("xrLocateSpace outside a step");
  }
  location->locationFlags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT
    | XR_SPACE_LOCATION_POSITION_VALID_BIT;
  location->pose = gState->mStep->mHmdPose;
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL xrEnumerateInstanceExtensionProperties(
  const char*,
  uint32_t,
  uint32_t* count,
  XrExtensionProperties*) {
  *count = 0;
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL xrEnumerateSwapchainFormats(
  XrSession,
  uint32_t capacity,
  uint32_t* count,
  int64_t* formats) {
  const auto& available = gState->mScript.mSwapchainFormats;
  *count = static_cast<uint32_t>(available.size());
  if (capacity == 0) {
    return XR_SUCCESS;
  }
  if (capacity < available.size()) {
    return XR_ERROR_SIZE_INSUFFICIENT;
  }
  // A Vulkan session lists the VkFormat for each scripted DXGI format, as a
  // real runtime lists the formats of the session's graphics API.
  std::ranges::transform(available, formats, [](int64_t format) -> int64_t {
    if (!gState->mVulkan) {
      return format;
    }
    switch (format) {
      case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return VK_FORMAT_B8G8R8A8_SRGB;
      case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return VK_FORMAT_R8G8B8A8_SRGB;
      default:
        return format;
    }
  });
  return XR_SUCCESS;
}

XrResult CreateImages11(const XrSwapchainCreateInfo& info, FakeSwapchain& sc) {
  const auto& device = gState->mDevice;
  D3D11_TEXTURE2D_DESC desc {
    .Width = info.width,
    .Height = info.height,
    .MipLevels = 1,
    .ArraySize = 1,
    // As real runtimes: typeless, so the app picks UNORM or SRGB views.
    .Format = TypelessFormat(info.format),
    .SampleDesc = {1, 0},
    .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
  };
  for (uint32_t i = 0; i < SwapchainImageCount; ++i) {
    if (FAILED(device.mDevice->CreateTexture2D(
          &desc, nullptr, sc.mImages.emplace_back().put()))) {
      return Fail("CreateTexture2D(swapchain)");
    }
  }
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  if (FAILED(
        device.mDevice->CreateTexture2D(&desc, nullptr, sc.mStaging.put()))) {
    return Fail("CreateTexture2D(staging)");
  }
  return XR_SUCCESS;
}

XrResult CreateImages12(const XrSwapchainCreateInfo& info, FakeSwapchain& sc) {
  const auto d3d12 = gState->mDevice12;
  const D3D12_HEAP_PROPERTIES defaultHeap {.Type = D3D12_HEAP_TYPE_DEFAULT};
  const D3D12_RESOURCE_DESC desc {
    .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
    .Width = info.width,
    .Height = info.height,
    .DepthOrArraySize = 1,
    .MipLevels = 1,
    .Format = TypelessFormat(info.format),
    .SampleDesc = {1, 0},
    .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
  };
  for (uint32_t i = 0; i < SwapchainImageCount; ++i) {
    // Acquired D3D12 color images are in RENDER_TARGET, per the spec.
    if (FAILED(d3d12->mDevice->CreateCommittedResource(
          &defaultHeap,
          D3D12_HEAP_FLAG_NONE,
          &desc,
          D3D12_RESOURCE_STATE_RENDER_TARGET,
          nullptr,
          IID_PPV_ARGS(sc.mImages12.emplace_back().put())))) {
      return Fail("CreateCommittedResource(swapchain)");
    }
  }
  // Rows padded to D3D12_TEXTURE_DATA_PITCH_ALIGNMENT (256 bytes).
  uint64_t readbackBytes {};
  d3d12->mDevice->GetCopyableFootprints(
    &desc, 0, 1, 0, &sc.mFootprint, nullptr, nullptr, &readbackBytes);
  const D3D12_HEAP_PROPERTIES readbackHeap {
    .Type = D3D12_HEAP_TYPE_READBACK};
  const D3D12_RESOURCE_DESC bufferDesc {
    .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
    .Width = readbackBytes,
    .Height = 1,
    .DepthOrArraySize = 1,
    .MipLevels = 1,
    .SampleDesc = {1, 0},
    .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
  };
  if (FAILED(d3d12->mDevice->CreateCommittedResource(
        &readbackHeap,
        D3D12_HEAP_FLAG_NONE,
        &bufferDesc,
        D3D12_RESOURCE_STATE_COPY_DEST,
        nullptr,
        IID_PPV_ARGS(sc.mReadback.put())))) {
    return Fail("CreateCommittedResource(readback)");
  }
  return XR_SUCCESS;
}

XrResult CreateImagesVk(const XrSwapchainCreateInfo& info, FakeSwapchain& sc) {
  auto& vk = *gState->mVulkan;
  const auto& f = vk.mFns;
  const VkImageCreateInfo imageInfo {
    .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
    // As real runtimes for XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT: the layer
    // renders through UNORM views.
    .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
    .imageType = VK_IMAGE_TYPE_2D,
    .format = static_cast<VkFormat>(info.format),
    .extent = {info.width, info.height, 1},
    .mipLevels = 1,
    .arrayLayers = 1,
    .samples = VK_SAMPLE_COUNT_1_BIT,
    .tiling = VK_IMAGE_TILING_OPTIMAL,
    .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
      | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
    .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
  };
  for (uint32_t i = 0; i < SwapchainImageCount; ++i) {
    VkImage image {};
    if (
      f.vkCreateImage(vk.mDevice, &imageInfo, nullptr, &image)
      != VK_SUCCESS) {
      return Fail("vkCreateImage(swapchain)");
    }
    vk.mImages.push_back(image);
    sc.mImagesVk.push_back(image);
    VkMemoryRequirements requirements {};
    f.vkGetImageMemoryRequirements(vk.mDevice, image, &requirements);
    const auto memory =
      AllocateVk(vk, requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (
      !memory
      || f.vkBindImageMemory(vk.mDevice, image, memory, 0) != VK_SUCCESS) {
      return Fail("allocating swapchain image memory");
    }
  }

  const VkBufferCreateInfo bufferInfo {
    .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
    .size = VkDeviceSize {info.width} * info.height * 4,
    .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
    .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
  };
  if (
    f.vkCreateBuffer(vk.mDevice, &bufferInfo, nullptr, &sc.mReadbackVk)
    != VK_SUCCESS) {
    return Fail("vkCreateBuffer(readback)");
  }
  vk.mBuffers.push_back(sc.mReadbackVk);
  VkMemoryRequirements requirements {};
  f.vkGetBufferMemoryRequirements(vk.mDevice, sc.mReadbackVk, &requirements);
  sc.mReadbackMemoryVk = AllocateVk(
    vk,
    requirements,
    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  if (
    !sc.mReadbackMemoryVk
    || f.vkBindBufferMemory(
         vk.mDevice, sc.mReadbackVk, sc.mReadbackMemoryVk, 0)
      != VK_SUCCESS) {
    return Fail("allocating readback memory");
  }

  // Acquired Vulkan color images are in COLOR_ATTACHMENT_OPTIMAL, per the spec.
  const bool transitioned = SubmitVk(vk, [&](VkCommandBuffer cb) {
    std::vector<VkImageMemoryBarrier> barriers;
    for (const auto image: sc.mImagesVk) {
      barriers.push_back(ImageBarrier(
        image,
        VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        0,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT));
    }
    f.vkCmdPipelineBarrier(
      cb,
      VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
      0,
      0,
      nullptr,
      0,
      nullptr,
      static_cast<uint32_t>(barriers.size()),
      barriers.data());
  });
  return transitioned ? XR_SUCCESS
                      : Fail("moving swapchain images to COLOR_ATTACHMENT");
}

XRAPI_ATTR XrResult XRAPI_CALL xrCreateSwapchain(
  XrSession,
  const XrSwapchainCreateInfo* info,
  XrSwapchain* swapchain) {
  FakeSwapchain sc {
    .mOrdinal = static_cast<int>(gState->mSwapchains.size()),
    .mFormat = info->format,
    .mWidth = info->width,
    .mHeight = info->height,
  };
  const auto created = gState->mVulkan ? CreateImagesVk(*info, sc)
    : gState->mDevice12                ? CreateImages12(*info, sc)
                                       : CreateImages11(*info, sc);
  if (XR_FAILED(created)) {
    return created;
  }

  gState->mSwapchainEvents.push_back(
    {.mCreated = true,
     .mOrdinal = sc.mOrdinal,
     .mFrameCount = gState->mFrames.size()});
  const auto handle = gState->mNextHandle++;
  gState->mSwapchains.emplace(handle, std::move(sc));
  *swapchain = ToHandle<XrSwapchain>(handle);
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL xrDestroySwapchain(XrSwapchain swapchain) {
  // Kept: ordinals are creation order, and quads refer to it by handle.
  const auto sc = FindSwapchain(swapchain);
  if (!sc) {
    return Fail("xrDestroySwapchain: unknown swapchain");
  }
  if (gState->mSessionDestroyed) {
    return Fail("xrDestroySwapchain after xrDestroySession");
  }
  gState->mSwapchainEvents.push_back(
    {.mCreated = false,
     .mOrdinal = sc->mOrdinal,
     .mFrameCount = gState->mFrames.size()});
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL xrEnumerateSwapchainImages(
  XrSwapchain swapchain,
  uint32_t capacity,
  uint32_t* count,
  XrSwapchainImageBaseHeader* images) {
  const auto sc = FindSwapchain(swapchain);
  if (!sc) {
    return Fail("xrEnumerateSwapchainImages: unknown swapchain");
  }
  *count = SwapchainImageCount;
  if (capacity == 0) {
    return XR_SUCCESS;
  }
  if (capacity < SwapchainImageCount) {
    return XR_ERROR_SIZE_INSUFFICIENT;
  }
  for (uint32_t i = 0; i < SwapchainImageCount; ++i) {
    if (gState->mVulkan) {
      reinterpret_cast<XrSwapchainImageVulkanKHR*>(images)[i].image =
        sc->mImagesVk[i];
    } else if (gState->mDevice12) {
      reinterpret_cast<XrSwapchainImageD3D12KHR*>(images)[i].texture =
        sc->mImages12[i].get();
    } else {
      reinterpret_cast<XrSwapchainImageD3D11KHR*>(images)[i].texture =
        sc->mImages[i].get();
    }
  }
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL xrAcquireSwapchainImage(
  XrSwapchain swapchain,
  const XrSwapchainImageAcquireInfo*,
  uint32_t* index) {
  const auto sc = FindSwapchain(swapchain);
  if (!sc) {
    return Fail("xrAcquireSwapchainImage: unknown swapchain");
  }
  sc->mAcquired = sc->mNextImage;
  sc->mNextImage = (sc->mNextImage + 1) % SwapchainImageCount;
  *index = sc->mAcquired;
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL
xrWaitSwapchainImage(XrSwapchain, const XrSwapchainImageWaitInfo*) {
  return XR_SUCCESS;
}

void RecordReleased(
  const FakeSwapchain& sc,
  const void* data,
  uint64_t rowPitch) {
  const auto rowBytes = sc.mWidth * 4;
  gState->mReleasedPixels.resize(rowBytes * sc.mHeight);
  for (uint32_t y = 0; y < sc.mHeight; ++y) {
    memcpy(
      gState->mReleasedPixels.data() + y * rowBytes,
      static_cast<const uint8_t*>(data) + y * rowPitch,
      rowBytes);
  }
  gState->mReleasedWidth = sc.mWidth;
  gState->mReleasedFormat = sc.mFormat;
}

XrResult ReadBack11(const FakeSwapchain& sc) {
  const auto& ctx = gState->mDevice.mContext;
  ctx->CopyResource(sc.mStaging.get(), sc.mImages[sc.mAcquired].get());
  D3D11_MAPPED_SUBRESOURCE mapped {};
  if (FAILED(ctx->Map(sc.mStaging.get(), 0, D3D11_MAP_READ, 0, &mapped))) {
    return Fail("Map(staging)");
  }
  RecordReleased(sc, mapped.pData, mapped.RowPitch);
  ctx->Unmap(sc.mStaging.get(), 0);
  return XR_SUCCESS;
}

D3D12_RESOURCE_BARRIER Transition(
  ID3D12Resource* resource,
  D3D12_RESOURCE_STATES before,
  D3D12_RESOURCE_STATES after) {
  return {
    .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
    .Transition = {
      .pResource = resource,
      .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
      .StateBefore = before,
      .StateAfter = after,
    },
  };
}

XrResult ReadBack12(const FakeSwapchain& sc) {
  auto& d3d12 = *gState->mDevice12;
  // The layer's work is on the same queue; waiting also frees the allocator.
  if (!WaitForQueue(d3d12)) {
    return Fail("waiting for the D3D12 queue before the readback");
  }
  const auto image = sc.mImages12[sc.mAcquired].get();
  const auto& list = d3d12.mList;
  if (
    FAILED(d3d12.mAllocator->Reset())
    || FAILED(list->Reset(d3d12.mAllocator.get(), nullptr))) {
    return Fail("resetting the D3D12 command list");
  }
  const auto toCopy = Transition(
    image,
    D3D12_RESOURCE_STATE_RENDER_TARGET,
    D3D12_RESOURCE_STATE_COPY_SOURCE);
  list->ResourceBarrier(1, &toCopy);
  const D3D12_TEXTURE_COPY_LOCATION dst {
    .pResource = sc.mReadback.get(),
    .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
    .PlacedFootprint = sc.mFootprint,
  };
  const D3D12_TEXTURE_COPY_LOCATION src {
    .pResource = image,
    .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
    .SubresourceIndex = 0,
  };
  list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
  const auto toRenderTarget = Transition(
    image,
    D3D12_RESOURCE_STATE_COPY_SOURCE,
    D3D12_RESOURCE_STATE_RENDER_TARGET);
  list->ResourceBarrier(1, &toRenderTarget);
  if (FAILED(list->Close())) {
    return Fail("ID3D12GraphicsCommandList::Close");
  }
  ID3D12CommandList* lists[] {list.get()};
  d3d12.mQueue->ExecuteCommandLists(1, lists);
  if (!WaitForQueue(d3d12)) {
    return Fail("waiting for the D3D12 readback");
  }
  void* data {};
  // nullptr: the CPU may read the whole buffer.
  if (FAILED(sc.mReadback->Map(0, nullptr, &data))) {
    return Fail("Map(readback)");
  }
  RecordReleased(sc, data, sc.mFootprint.Footprint.RowPitch);
  const D3D12_RANGE noWrites {};
  sc.mReadback->Unmap(0, &noWrites);
  return XR_SUCCESS;
}

XrResult ReadBackVk(const FakeSwapchain& sc) {
  auto& vk = *gState->mVulkan;
  const auto& f = vk.mFns;
  // The layer's work is on the same queue.
  if (f.vkQueueWaitIdle(vk.mQueue) != VK_SUCCESS) {
    return Fail("waiting for the Vulkan queue before the readback");
  }
  const auto image = sc.mImagesVk[sc.mAcquired];
  const bool copied = SubmitVk(vk, [&](VkCommandBuffer cb) {
    const auto toCopy = ImageBarrier(
      image,
      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
      VK_ACCESS_TRANSFER_READ_BIT);
    f.vkCmdPipelineBarrier(
      cb,
      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      0,
      0,
      nullptr,
      0,
      nullptr,
      1,
      &toCopy);
    // Tightly packed: bufferRowLength 0.
    const VkBufferImageCopy region {
      .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
      .imageExtent = {sc.mWidth, sc.mHeight, 1},
    };
    f.vkCmdCopyImageToBuffer(
      cb,
      image,
      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      sc.mReadbackVk,
      1,
      &region);
    const auto toColorAttachment = ImageBarrier(
      image,
      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      0,
      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    const VkBufferMemoryBarrier toHost {
      .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .buffer = sc.mReadbackVk,
      .size = VK_WHOLE_SIZE,
    };
    f.vkCmdPipelineBarrier(
      cb,
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
        | VK_PIPELINE_STAGE_HOST_BIT,
      0,
      0,
      nullptr,
      1,
      &toHost,
      1,
      &toColorAttachment);
  });
  if (!copied) {
    return Fail("the Vulkan readback");
  }
  void* data {};
  if (
    f.vkMapMemory(
      vk.mDevice, sc.mReadbackMemoryVk, 0, VK_WHOLE_SIZE, 0, &data)
    != VK_SUCCESS) {
    return Fail("vkMapMemory(readback)");
  }
  RecordReleased(sc, data, sc.mWidth * 4);
  f.vkUnmapMemory(vk.mDevice, sc.mReadbackMemoryVk);
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL xrReleaseSwapchainImage(
  XrSwapchain swapchain,
  const XrSwapchainImageReleaseInfo*) {
  const auto sc = FindSwapchain(swapchain);
  if (!sc) {
    return Fail("xrReleaseSwapchainImage: unknown swapchain");
  }
  return gState->mVulkan ? ReadBackVk(*sc)
    : gState->mDevice12  ? ReadBack12(*sc)
                         : ReadBack11(*sc);
}

// XR_KHR_vulkan_enable2, as a runtime: the layer's create info goes to Vulkan
// unchanged, so its extension merge is what Vulkan sees.
XRAPI_ATTR XrResult XRAPI_CALL xrCreateVulkanInstanceKHR(
  XrInstance,
  const XrVulkanInstanceCreateInfoKHR* info,
  VkInstance* instance,
  VkResult* result) {
  const auto vk = gState->mVulkan;
  if (!vk) {
    return Fail("xrCreateVulkanInstanceKHR in a non-Vulkan run");
  }
  const auto& createInfo = *info->vulkanCreateInfo;
  vk->mExtensions.mInstance.assign(
    createInfo.ppEnabledExtensionNames,
    createInfo.ppEnabledExtensionNames + createInfo.enabledExtensionCount);
  const auto create = reinterpret_cast<PFN_vkCreateInstance>(
    info->pfnGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
  if (!create) {
    return Fail("xrCreateVulkanInstanceKHR: no vkCreateInstance");
  }
  *result = create(&createInfo, info->vulkanAllocator, instance);
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL xrCreateVulkanDeviceKHR(
  XrInstance,
  const XrVulkanDeviceCreateInfoKHR* info,
  VkDevice* device,
  VkResult* result) {
  const auto vk = gState->mVulkan;
  if (!vk) {
    return Fail("xrCreateVulkanDeviceKHR in a non-Vulkan run");
  }
  if (info->vulkanPhysicalDevice != vk->mPhysicalDevice) {
    return Fail("xrCreateVulkanDeviceKHR: not the feeder's adapter");
  }
  const auto& createInfo = *info->vulkanCreateInfo;
  vk->mExtensions.mDevice.assign(
    createInfo.ppEnabledExtensionNames,
    createInfo.ppEnabledExtensionNames + createInfo.enabledExtensionCount);
  const auto create = reinterpret_cast<PFN_vkCreateDevice>(
    info->pfnGetInstanceProcAddr(vk->mInstance, "vkCreateDevice"));
  if (!create) {
    return Fail("xrCreateVulkanDeviceKHR: no vkCreateDevice");
  }
  *result = create(
    info->vulkanPhysicalDevice, &createInfo, info->vulkanAllocator, device);
  return XR_SUCCESS;
}

const char* SpaceName(const XrSpace space) {
  const auto it = gState->mSpaces.find(FromHandle(space));
  if (it == gState->mSpaces.end()) {
    return "OTHER";
  }
  switch (it->second) {
    case XR_REFERENCE_SPACE_TYPE_LOCAL:
      return "LOCAL";
    case XR_REFERENCE_SPACE_TYPE_VIEW:
      return "VIEW";
    default:
      return "OTHER";
  }
}

XRAPI_ATTR XrResult XRAPI_CALL
xrEndFrame(XrSession, const XrFrameEndInfo* info) {
  const auto& game = gState->mGameLayers;
  const auto gameInfo = gState->mGameEndInfo;
  if (!gameInfo) {
    return Fail("xrEndFrame outside a step");
  }
  RecordedFrame frame {
    .mGameLayersForwardedUnchanged = info->type == gameInfo->type
      && info->next == gameInfo->next
      && info->displayTime == gameInfo->displayTime
      && info->environmentBlendMode == gameInfo->environmentBlendMode
      && info->layerCount >= game.size()
      && std::equal(game.begin(), game.end(), info->layers),
    .mGameLayersPointerForwarded = info->layers == gameInfo->layers,
    .mLayerCount = info->layerCount,
    .mSwapchainPixels = std::exchange(gState->mReleasedPixels, {}),
    .mSwapchainWidth = std::exchange(gState->mReleasedWidth, 0),
    .mSwapchainFormat = std::exchange(gState->mReleasedFormat, 0),
  };
  for (auto i = static_cast<uint32_t>(game.size()); i < info->layerCount; ++i) {
    if (info->layers[i]->type != XR_TYPE_COMPOSITION_LAYER_QUAD) {
      continue;
    }
    const auto& quad =
      *reinterpret_cast<const XrCompositionLayerQuad*>(info->layers[i]);
    const auto sc = FindSwapchain(quad.subImage.swapchain);
    frame.mQuads.push_back({
      .mPose = quad.pose,
      .mSize = quad.size,
      .mSwapchainOrdinal = sc ? sc->mOrdinal : -1,
      .mImageRect = quad.subImage.imageRect,
      .mImageArrayIndex = quad.subImage.imageArrayIndex,
      .mFlags = quad.layerFlags,
      .mEye = quad.eyeVisibility,
      .mSpace = SpaceName(quad.space),
    });
  }
  gState->mFrames.push_back(std::move(frame));
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL xrGetInstanceProcAddr(
  XrInstance,
  const char* nameCStr,
  PFN_xrVoidFunction* function) {
  const std::string_view name {nameCStr};
#define FAKE_FN(fn) \
  if (name == #fn) { \
    *function = reinterpret_cast<PFN_xrVoidFunction>(&Fake::fn); \
    return XR_SUCCESS; \
  }
  // Every function in OPENKNEEBOARD_NEXT_OPENXR_FUNCS.
  FAKE_FN(xrGetInstanceProcAddr)
  FAKE_FN(xrCreateVulkanInstanceKHR)
  FAKE_FN(xrCreateVulkanDeviceKHR)
  FAKE_FN(xrCreateSession)
  FAKE_FN(xrDestroySession)
  FAKE_FN(xrDestroyInstance)
  FAKE_FN(xrEndFrame)
  FAKE_FN(xrAcquireSwapchainImage)
  FAKE_FN(xrCreateReferenceSpace)
  FAKE_FN(xrCreateSwapchain)
  FAKE_FN(xrDestroySpace)
  FAKE_FN(xrDestroySwapchain)
  FAKE_FN(xrEnumerateInstanceExtensionProperties)
  FAKE_FN(xrEnumerateSwapchainFormats)
  FAKE_FN(xrEnumerateSwapchainImages)
  FAKE_FN(xrGetInstanceProperties)
  FAKE_FN(xrGetSystemProperties)
  FAKE_FN(xrLocateSpace)
  FAKE_FN(xrReleaseSwapchainImage)
  FAKE_FN(xrWaitSwapchainImage)
#undef FAKE_FN
  *function = nullptr;
  return XR_ERROR_FUNCTION_UNSUPPORTED;
}

}// namespace Fake

using NegotiateFn = XrResult(XRAPI_PTR*)(
  const XrNegotiateLoaderInfo*,
  const char*,
  XrNegotiateApiLayerRequest*);

template <class T>
T GetLayerFn(
  PFN_xrGetInstanceProcAddr gipa,
  XrInstance instance,
  const char* name) {
  PFN_xrVoidFunction fn {nullptr};
  CheckXR(gipa(instance, name, &fn), name);
  Check(fn != nullptr, name);
  return reinterpret_cast<T>(fn);
}

}// namespace

bool HarnessOpenKneeboardRunning() {
  // As SHMTest does: a reader only opens if a writer already exists.
  class Probe final : public SHM::Reader {
   public:
    using SHM::Reader::Reader;

   protected:
    void OnSessionChanged() override {}
  };
  const Probe probe(SHM::ConsumerKind::Viewer, /* GPU LUID */ 0);
  return static_cast<bool>(probe);
}

bool HarnessSupported(HarnessGraphicsApi api) {
  switch (api) {
    case HarnessGraphicsApi::D3D11:
      return ProbeResult().has_value();
    case HarnessGraphicsApi::D3D12:
      return Probe12Result();
    case HarnessGraphicsApi::Vulkan:
      return ProbeVulkanResult();
  }
  return false;
}

std::string HarnessSkipMessage(HarnessGraphicsApi api) {
  switch (api) {
    case HarnessGraphicsApi::D3D11:
      return "no D3D11 adapter supports shared NT-handle textures and fences";
    case HarnessGraphicsApi::D3D12:
      return "no D3D11 adapter supports shared NT-handle textures and fences "
             "that a D3D12 device on the same adapter can open";
    case HarnessGraphicsApi::Vulkan:
      return "no D3D11 adapter supports shared NT-handle textures and fences "
             "that a Vulkan device on the same adapter can import with the "
             "extensions the layers require";
  }
  return {};
}

const std::vector<std::string>& HarnessVulkanRequiredInstanceExtensions() {
  static const std::vector<std::string> sNames {
    // SpriteBatch
    VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME,
    VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
    // SHM::Vulkan::Reader
    VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME,
    VK_KHR_EXTERNAL_SEMAPHORE_CAPABILITIES_EXTENSION_NAME,
  };
  return sNames;
}

const std::vector<std::string>& HarnessVulkanRequiredDeviceExtensions() {
  static const std::vector<std::string> sNames {
    // SpriteBatch
    VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME,
    VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME,
    VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME,
    VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME,
    VK_KHR_DEVICE_GROUP_EXTENSION_NAME,
    VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME,
    VK_KHR_MAINTENANCE2_EXTENSION_NAME,
    VK_KHR_MAINTENANCE3_EXTENSION_NAME,
    VK_KHR_MULTIVIEW_EXTENSION_NAME,
    VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME,
    // SHM::Vulkan::Reader
    VK_KHR_BIND_MEMORY_2_EXTENSION_NAME,
    VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME,
    VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME,
    VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME,
    VK_KHR_EXTERNAL_SEMAPHORE_EXTENSION_NAME,
    VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME,
    VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME,
    VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME,
  };
  return sNames;
}

std::string HarnessAdapterDescription() {
  return ProbeResult() ? ProbeResult()->second : std::string {};
}

std::vector<RecordedFrame> RunHarness(
  const std::filesystem::path& layerDll,
  const HarnessScript& script,
  std::vector<SwapchainEvent>* swapchainEvents,
  HarnessVulkanExtensions* vulkanExtensions) {
  Check(
    HarnessSupported(script.mGraphicsApi),
    HarnessSkipMessage(script.mGraphicsApi));
  const auto device = CreateDevice(ProbeResult()->first);
  Check(device.has_value(), "D3D11CreateDevice");

  ///// Feeder /////
  const auto pattern = MakePattern(script.mSourceTextureSize);
  const auto shared =
    CreateShared(*device, script.mSourceTextureSize, &pattern);
  Check(shared.has_value(), "creating the shared texture and fence");
  SHM::ActiveConsumers::SetActiveInGameViewID({});
  SHM::Writer writer {device->mLuid};
  Check(static_cast<bool>(writer), "SHM::Writer");

  std::optional<Device12> device12;
  if (script.mGraphicsApi == HarnessGraphicsApi::D3D12) {
    device12 = CreateSession12(device->mLuid);
  }
  // Destroyed after the layer is torn down and the DLL freed.
  std::optional<VulkanSession> vulkan;
  if (script.mGraphicsApi == HarnessGraphicsApi::Vulkan) {
    // The layer's Vulkan state lives until its DLL unloads (FreeLibrary at the
    // end of each run does unload the C++ layer). If it is still loaded, a
    // second xrCreateVulkanInstanceKHR would terminate the process: fail.
    // ponytail: keyed by path; a copy of the same DLL elsewhere would slip by.
    static std::set<std::filesystem::path> sVulkanLayers;
    Check(
      sVulkanLayers.insert(layerDll).second
        || !GetModuleHandleW(layerDll.c_str()),
      "this layer DLL ran a Vulkan session in this process and is still "
      "loaded, so a second xrCreateVulkanInstanceKHR would terminate the "
      "process; run each Vulkan case in its own process");
    vulkan.emplace();
    Check(
      LoadVulkanFns(vulkan->mFns, VK_NULL_HANDLE),
      "loading Vulkan global functions");
  }
  State state {
    .mScript = script,
    .mDevice = *device,
    .mDevice12 = device12 ? &*device12 : nullptr,
    .mVulkan = vulkan ? &*vulkan : nullptr,
  };
  gState = &state;
  const std::unique_ptr<State*, void (*)(State**)> resetState {
    &gState, [](State** p) { *p = nullptr; }};

  ///// Layer /////
  const std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)>
    module {LoadLibraryW(layerDll.c_str()), &FreeLibrary};
  Check(module != nullptr, std::format("LoadLibraryW: {}", GetLastError()));
  const auto negotiate = reinterpret_cast<NegotiateFn>(GetProcAddress(
    module.get(), "OpenKneeboard_xrNegotiateLoaderApiLayerInterface"));
  Check(negotiate != nullptr, "negotiate export");

  const std::string layerName {OpenXRApiLayerName};
  XrNegotiateLoaderInfo loaderInfo {
    .structType = XR_LOADER_INTERFACE_STRUCT_LOADER_INFO,
    .structVersion = XR_LOADER_INFO_STRUCT_VERSION,
    .structSize = sizeof(XrNegotiateLoaderInfo),
    .minInterfaceVersion = 1,
    .maxInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION,
    .minApiVersion = XR_MAKE_VERSION(1, 0, 0),
    .maxApiVersion = XR_CURRENT_API_VERSION,
  };
  XrNegotiateApiLayerRequest request {
    .structType = XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST,
    .structVersion = XR_API_LAYER_INFO_STRUCT_VERSION,
    .structSize = sizeof(XrNegotiateApiLayerRequest),
  };
  CheckXR(negotiate(&loaderInfo, layerName.c_str(), &request), "negotiate");

  XrApiLayerNextInfo nextInfo {
    .structType = XR_LOADER_INTERFACE_STRUCT_API_LAYER_NEXT_INFO,
    .structVersion = XR_API_LAYER_NEXT_INFO_STRUCT_VERSION,
    .structSize = sizeof(XrApiLayerNextInfo),
    .nextGetInstanceProcAddr = &Fake::xrGetInstanceProcAddr,
    .nextCreateApiLayerInstance = &Fake::createApiLayerInstance,
  };
  strncpy_s(nextInfo.layerName, layerName.c_str(), _TRUNCATE);
  XrApiLayerCreateInfo layerCreateInfo {
    .structType = XR_LOADER_INTERFACE_STRUCT_API_LAYER_CREATE_INFO,
    .structVersion = XR_API_LAYER_CREATE_INFO_STRUCT_VERSION,
    .structSize = sizeof(XrApiLayerCreateInfo),
    .nextInfo = &nextInfo,
  };
  XrInstanceCreateInfo instanceInfo {.type = XR_TYPE_INSTANCE_CREATE_INFO};
  strncpy_s(
    instanceInfo.applicationInfo.applicationName, "OKBLayerHarness", _TRUNCATE);
  instanceInfo.applicationInfo.apiVersion = XR_CURRENT_API_VERSION;
  const char* const vulkanXrExtensions[] {XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME};
  if (vulkan) {
    instanceInfo.enabledExtensionCount = 1;
    instanceInfo.enabledExtensionNames = vulkanXrExtensions;
  }
  // Rethrows a fake-runtime error once the layer call has returned.
  const auto checkLayerCall = [&state](XrResult result, std::string_view what) {
    if (!state.mError.empty()) {
      throw std::runtime_error(std::exchange(state.mError, {}));
    }
    CheckXR(result, what);
  };

  XrInstance instance {};
  checkLayerCall(
    request.createApiLayerInstance(&instanceInfo, &layerCreateInfo, &instance),
    "createApiLayerInstance");

  const auto gipa = request.getInstanceProcAddr;
  const auto layerDestroyInstance =
    GetLayerFn<PFN_xrDestroyInstance>(gipa, instance, "xrDestroyInstance");
  // If the driver throws, still tear the layer down before FreeLibrary.
  const scope_fail destroyInstanceOnThrow {
    [&] { layerDestroyInstance(instance); }};
  const auto layerCreateSession =
    GetLayerFn<PFN_xrCreateSession>(gipa, instance, "xrCreateSession");
  const auto layerEndFrame =
    GetLayerFn<PFN_xrEndFrame>(gipa, instance, "xrEndFrame");
  const auto layerDestroySession =
    GetLayerFn<PFN_xrDestroySession>(gipa, instance, "xrDestroySession");

  // As a game: create the Vulkan instance and device through the layer before
  // xrCreateSession.
  if (vulkan) {
    CreateVulkanThroughLayer(
      *vulkan,
      device->mLuid,
      GetLayerFn<PFN_xrCreateVulkanInstanceKHR>(
        gipa, instance, "xrCreateVulkanInstanceKHR"),
      GetLayerFn<PFN_xrCreateVulkanDeviceKHR>(
        gipa, instance, "xrCreateVulkanDeviceKHR"),
      instance,
      SystemId,
      checkLayerCall);
  }

  const XrGraphicsBindingD3D11KHR binding11 {
    .type = XR_TYPE_GRAPHICS_BINDING_D3D11_KHR,
    .device = device->mDevice.get(),
  };
  const XrGraphicsBindingD3D12KHR binding12 {
    .type = XR_TYPE_GRAPHICS_BINDING_D3D12_KHR,
    .device = device12 ? device12->mDevice.get() : nullptr,
    .queue = device12 ? device12->mQueue.get() : nullptr,
  };
  const XrGraphicsBindingVulkan2KHR bindingVk {
    .type = XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR,
    .instance = vulkan ? vulkan->mInstance : VK_NULL_HANDLE,
    .physicalDevice = vulkan ? vulkan->mPhysicalDevice : VK_NULL_HANDLE,
    .device = vulkan ? vulkan->mDevice : VK_NULL_HANDLE,
    .queueFamilyIndex = vulkan ? vulkan->mQueueFamily : 0,
    .queueIndex = 0,
  };
  XrSessionCreateInfo sessionInfo {
    .type = XR_TYPE_SESSION_CREATE_INFO,
    .next = vulkan     ? static_cast<const void*>(&bindingVk)
      : device12 ? static_cast<const void*>(&binding12)
                 : &binding11,
    .systemId = SystemId,
  };
  XrSession session {};
  checkLayerCall(
    layerCreateSession(instance, &sessionInfo, &session), "xrCreateSession");
  const scope_fail destroySessionOnThrow {
    [&] { layerDestroySession(session); }};

  // Opaque to the layer and the fake: only its address is compared.
  const XrBaseInStructure endInfoNext {.type = XR_TYPE_UNKNOWN};

  ///// Steps /////
  for (size_t stepIndex = 0; stepIndex < script.mSteps.size(); ++stepIndex) {
    const auto& step = script.mSteps[stepIndex];
    state.mStep = &step;
    SHM::ActiveConsumers::SetActiveInGameViewID(
      ActiveInGameViewSentinel(stepIndex));
    if (step.mFeederSilence > std::chrono::milliseconds::zero()) {
      const auto until = std::chrono::steady_clock::now() + step.mFeederSilence;
      while (std::chrono::steady_clock::now() < until) {
        if (step.mHeartbeatDuringSilence) {
          std::unique_lock lock(writer);
          writer.Heartbeat();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds {100});
      }
    } else {
      std::unique_lock lock(writer);
      if (step.mDetach) {
        writer.Detach();
      } else {
        const auto info = writer.BeginFrame();
        if (step.mSignalFence) {
          CheckHR(
            device->mContext->Signal(shared->mFence.get(), info.mFenceOut),
            "ID3D11DeviceContext4::Signal");
          device->mContext->Flush();
          // The layer polls the fence and never waits, so the signal must have
          // landed before the frame is submitted, or a parity run is a race.
          CheckHR(
            shared->mFence->SetEventOnCompletion(info.mFenceOut, nullptr),
            "ID3D11Fence::SetEventOnCompletion");
        }
        writer.SubmitFrame(
          info,
          step.mConfig,
          step.mLayers,
          shared->mTextureHandle.get(),
          shared->mFenceHandle.get());
      }
    }

    std::vector<XrCompositionLayerProjection> gameLayers(
      step.mGameLayerCount, {.type = XR_TYPE_COMPOSITION_LAYER_PROJECTION});
    state.mGameLayers.clear();
    for (const auto& layer: gameLayers) {
      state.mGameLayers.push_back(
        reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer));
    }
    const XrFrameEndInfo endInfo {
      .type = XR_TYPE_FRAME_END_INFO,
      .next = &endInfoNext,
      .displayTime =
        step.mDisplayTime.value_or(static_cast<XrTime>(stepIndex + 1)),
      .environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND,
      .layerCount = step.mGameLayerCount,
      .layers = state.mGameLayers.data(),
    };
    state.mGameEndInfo = &endInfo;
    const auto framesBefore = state.mFrames.size();
    checkLayerCall(layerEndFrame(session, &endInfo), "xrEndFrame");
    state.mGameEndInfo = nullptr;
    Check(
      state.mFrames.size() == framesBefore + 1,
      "the layer did not call the runtime's xrEndFrame exactly once");
    state.mFrames.back().mActiveInGameViewID =
      SHM::ActiveConsumers::Get().mActiveViewID;
  }
  state.mStep = nullptr;

  checkLayerCall(layerDestroySession(session), "xrDestroySession");
  checkLayerCall(layerDestroyInstance(instance), "xrDestroyInstance");
  if (swapchainEvents) {
    *swapchainEvents = std::move(state.mSwapchainEvents);
  }
  if (vulkanExtensions && vulkan) {
    *vulkanExtensions = std::move(vulkan->mExtensions);
  }
  return std::move(state.mFrames);
}

}// namespace OpenKneeboard::Tests

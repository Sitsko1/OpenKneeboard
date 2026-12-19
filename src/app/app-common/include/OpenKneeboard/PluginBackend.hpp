// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <OpenKneeboard/PluginDcsEvents.hpp>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

struct okb_plugin;
struct okb_plugin_host;

namespace OpenKneeboard {

namespace detail {
struct PluginCallbackContext;
}

// One running plugin (x64 only: PluginBackend.cpp is built only there).
//
// Every `okb_plugin_*` call runs in call order on this backend's own detached
// worker thread, so none of the methods block. Every callback reaches its
// `Callbacks` member only through `Post`.
//
// The worker holds a reference until its stop has finished, so the owner may
// drop its last reference right after `Stop()`. Without `Stop()` the plugin
// keeps running.
class PluginBackend final : public std::enable_shared_from_this<PluginBackend> {
 public:
  static constexpr int32_t StopStartFailed = -1;// not an OKB_PLUGIN_STOP_* code

  struct Spec {
    std::string mID;
    std::filesystem::path mWasm;
    std::filesystem::path mDataDir;
    std::string mPermissionsJSON;
  };
  struct Callbacks {
    std::function<void(uint64_t page, std::string message)> mPostToPage;
    std::function<void(std::string message)> mPostToAllPages;
    // Exactly once per `PageMessage` request, always before `mStopped`
    // (requests made after the stop excepted): the plugin's answer, or an
    // error such as "busy" or "plugin stopped".
    std::function<
      void(uint64_t request, std::expected<std::string, std::string> reply)>
      mReply;
    // Exactly once, after every reply to a request made before it.
    std::function<void(int32_t reason, std::string message)> mStopped;
  };
  // Runs work on the owner's thread, in the order posted. Called concurrently
  // from several threads (the worker, the plugin host's threads, and callers
  // of `PageMessage`), so it must be thread-safe and must not block.
  using Post = std::function<void(std::function<void()>)>;

  // `host` must outlive the backend's stop.
  static std::shared_ptr<PluginBackend>
  Create(const okb_plugin_host* host, Spec, Post, Callbacks);

  // All return at once; work runs in call order on the worker thread.
  void PageMessage(uint64_t page, uint64_t request, std::string message);
  void DcsEvent(PluginDcsEvent);
  void SetPages(std::vector<uint64_t>);
  void Stop();

 private:
  PluginBackend(const okb_plugin_host*, Spec, Post, Callbacks);

  // False once stopping: the caller then handles the call itself.
  bool Enqueue(std::function<void()>);
  void Run();
  void Start();
  void PostStopped(int32_t reason, std::string message);
  void PostReply(uint64_t request, std::string error);

  const okb_plugin_host* mHost;
  const Spec mSpec;
  const Post mPost;
  const Callbacks mCallbacks;

  std::mutex mMutex;
  std::condition_variable mWake;
  std::deque<std::function<void()>> mQueue;
  bool mStopping = false;// no more work is queued

  // Worker thread only.
  okb_plugin* mPlugin = nullptr;
  std::shared_ptr<detail::PluginCallbackContext> mContext;
  // Set if the plugin never started; reported once the queue is drained.
  std::optional<std::pair<int32_t, std::string>> mNotStarted;
};

}// namespace OpenKneeboard

// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.

// x64 only: CMake builds this file only where the plugin host exists.
#include <OpenKneeboard/PluginBackend.hpp>

#include <OpenKneeboard/dprint.hpp>
#include <OpenKneeboard/utf8.hpp>

#include <algorithm>
#include <format>
#include <thread>
#include <unordered_set>

#include <okb_plugin_ffi.h>

namespace OpenKneeboard {

// Shared by the worker and the C callbacks.
struct detail::PluginCallbackContext {
  std::string mID;
  PluginBackend::Post mPost;
  PluginBackend::Callbacks mCallbacks;

  // Requests accepted by the host and not yet answered.
  std::mutex mMutex;
  std::unordered_set<uint64_t> mPending;
  bool mStopped = false;

  // False once `stopped` has run: the request will not be answered.
  bool Accept(uint64_t request) {
    std::unique_lock lock(mMutex);
    if (mStopped) {
      return false;
    }
    mPending.insert(request);
    return true;
  }

  // False if `request` was already answered or failed by `stopped`.
  bool Finish(uint64_t request) {
    std::unique_lock lock(mMutex);
    return mPending.erase(request) > 0;
  }

  void PostReply(uint64_t request, std::expected<std::string, std::string> r) {
    mPost([f = mCallbacks.mReply, request, r = std::move(r)] {
      if (f) {
        f(request, r);
      }
    });
  }
};

namespace {

using CallbackContext = detail::PluginCallbackContext;

// The C callbacks' `context` is a heap `shared_ptr`, freed in `stopped`, or by
// `Start` if the plugin never starts.
using ContextHolder = std::shared_ptr<CallbackContext>;

auto& Context(void* context) { return **static_cast<ContextHolder*>(context); }

// noexcept: an exception must terminate rather than unwind into Rust frames.
void OnPostToPage(
  void* context,
  uint64_t page,
  const char* text,
  size_t len) noexcept {
  auto& ctx = Context(context);
  ctx.mPost([f = ctx.mCallbacks.mPostToPage, page, m = std::string(text, len)] {
    if (f) {
      f(page, m);
    }
  });
}

void OnPostToAllPages(void* context, const char* text, size_t len) noexcept {
  auto& ctx = Context(context);
  ctx.mPost([f = ctx.mCallbacks.mPostToAllPages, m = std::string(text, len)] {
    if (f) {
      f(m);
    }
  });
}

void OnPageReply(
  void* context,
  uint64_t request,
  bool ok,
  const char* text,
  size_t len) noexcept {
  auto& ctx = Context(context);
  if (!ctx.Finish(request)) {
    return;
  }
  std::expected<std::string, std::string> reply {std::string(text, len)};
  if (!ok) {
    reply = std::unexpected(std::move(*reply));
  }
  ctx.PostReply(request, std::move(reply));
}

void OnStopped(
  void* context,
  int32_t reason,
  const char* text,
  size_t len) noexcept {
  // Nothing calls back after `stopped`.
  const std::unique_ptr<ContextHolder> holder(
    static_cast<ContextHolder*>(context));
  const auto& ctx = *holder;
  std::vector<uint64_t> pending;
  {
    std::unique_lock lock(ctx->mMutex);
    ctx->mStopped = true;
    pending.assign(ctx->mPending.begin(), ctx->mPending.end());
    ctx->mPending.clear();
  }
  // `stopped` fails what is outstanding: answer it before `mStopped`.
  std::ranges::sort(pending);
  for (const auto request: pending) {
    ctx->PostReply(request, std::unexpected("plugin stopped"));
  }
  ctx->mPost(
    [f = ctx->mCallbacks.mStopped, reason, m = std::string(text, len)] {
      if (f) {
        f(reason, m);
      }
    });
}

void OnLog(
  void* context,
  int32_t level,
  const char* text,
  size_t len) noexcept {
  const auto& id = Context(context).mID;
  const std::string_view message(text, len);
  if (level >= OKB_PLUGIN_LOG_WARN) {
    // Not dprint.Error: that breaks into the debugger.
    dprint.Warning("[plugin {}] {}", id, message);
  } else {
    dprint("[plugin {}] {}", id, message);
  }
}

}// namespace

std::shared_ptr<PluginBackend> PluginBackend::Create(
  const okb_plugin_host* host,
  Spec spec,
  Post post,
  Callbacks callbacks) {
  std::shared_ptr<PluginBackend> ret(new PluginBackend(
    host, std::move(spec), std::move(post), std::move(callbacks)));
  // Detached; holding `self` until the stop has finished means dropping the
  // last outside reference never blocks.
  std::thread([self = ret] { self->Run(); }).detach();
  return ret;
}

PluginBackend::PluginBackend(
  const okb_plugin_host* host,
  Spec spec,
  Post post,
  Callbacks callbacks)
  : mHost(host),
    mSpec(std::move(spec)),
    mPost(std::move(post)),
    mCallbacks(std::move(callbacks)) {}

void PluginBackend::PageMessage(
  uint64_t page,
  uint64_t request,
  std::string message) {
  const auto queued =
    Enqueue([this, page, request, message = std::move(message)] {
      if (!mContext || !mContext->Accept(request)) {
        PostReply(request, "plugin stopped");
        return;
      }
      const auto result = okb_plugin_page_message(
        mPlugin, page, request, message.data(), message.size());
      if (result != OKB_PLUGIN_OK && !mContext->Finish(request)) {
        return;// `stopped` has already failed it
      }
      switch (result) {
        case OKB_PLUGIN_OK:
          return;// `page_reply` or `stopped` answers it
        case OKB_PLUGIN_BUSY:
          PostReply(request, "busy");
          return;
        case OKB_PLUGIN_STOPPED:
          PostReply(request, "plugin stopped");
          return;
        default:
          PostReply(request, std::format("plugin host error {}", result));
          return;
      }
    });
  if (!queued) {
    PostReply(request, "plugin stopped");
  }
}

void PluginBackend::DcsEvent(PluginDcsEvent event) {
  Enqueue([this, event = std::move(event)] {
    okb_plugin_dcs_event(
      mPlugin,
      event.mName.data(),
      event.mName.size(),
      event.mPayload.data(),
      event.mPayload.size());
  });
}

void PluginBackend::SetPages(std::vector<uint64_t> pages) {
  Enqueue([this, pages = std::move(pages)] {
    okb_plugin_set_pages(mPlugin, pages.data(), pages.size());
  });
}

void PluginBackend::Stop() {
  {
    std::unique_lock lock(mMutex);
    mStopping = true;
  }
  mWake.notify_all();
}

bool PluginBackend::Enqueue(std::function<void()> work) {
  {
    std::unique_lock lock(mMutex);
    if (mStopping) {
      return false;
    }
    mQueue.push_back(std::move(work));
  }
  mWake.notify_all();
  return true;
}

void PluginBackend::Run() {
  Start();
  // Runs what was queued before `Stop()`, in order, then stops the plugin.
  while (true) {
    std::function<void()> work;
    {
      std::unique_lock lock(mMutex);
      mWake.wait(lock, [this] { return mStopping || !mQueue.empty(); });
      if (mQueue.empty()) {
        break;
      }
      work = std::move(mQueue.front());
      mQueue.pop_front();
    }
    work();
  }
  if (mNotStarted) {
    // After the replies to what was queued, as `stopped` would be.
    PostStopped(mNotStarted->first, std::move(mNotStarted->second));
    return;
  }
  // Calls `stopped` before returning, if it has not run already.
  okb_plugin_stop(mPlugin);
  mPlugin = nullptr;
  mContext.reset();
}

void PluginBackend::Start() {
  bool stopping {};
  {
    std::unique_lock lock(mMutex);
    stopping = mStopping;
  }
  if (stopping) {
    mNotStarted.emplace(OKB_PLUGIN_STOP_REQUESTED, "stopped before it started");
    return;
  }

  auto context =
    std::make_shared<CallbackContext>(mSpec.mID, mPost, mCallbacks);
  auto holder = std::make_unique<ContextHolder>(context);
  const auto wasm = to_utf8(mSpec.mWasm);
  const auto dataDir = to_utf8(mSpec.mDataDir);
  const okb_plugin_spec spec {
    .id = mSpec.mID.data(),
    .id_len = mSpec.mID.size(),
    .wasm_path = wasm.data(),
    .wasm_path_len = wasm.size(),
    .data_dir = dataDir.data(),
    .data_dir_len = dataDir.size(),
    .permissions_json = mSpec.mPermissionsJSON.data(),
    .permissions_json_len = mSpec.mPermissionsJSON.size(),
  };
  const okb_plugin_callbacks callbacks {
    .context = holder.get(),
    .post_to_page = &OnPostToPage,
    .post_to_all_pages = &OnPostToAllPages,
    .page_reply = &OnPageReply,
    .stopped = &OnStopped,
    .log = &OnLog,
  };
  okb_plugin_string error {};
  mPlugin = okb_plugin_start(mHost, &spec, &callbacks, &error);
  std::string message(error.data ? error.data : "", error.len);
  okb_plugin_string_free(&error);

  if (mPlugin) {
    holder.release();// now owned by `OnStopped`
    mContext = std::move(context);
    return;
  }
  // No callback runs after a failed start; `holder` frees itself.
  {
    std::unique_lock lock(mMutex);
    mStopping = true;
  }
  if (message.empty()) {
    message = "the plugin failed to start";
  }
  dprint.Warning("[plugin {}] failed to start: {}", mSpec.mID, message);
  mNotStarted.emplace(StopStartFailed, std::move(message));
}

void PluginBackend::PostStopped(int32_t reason, std::string message) {
  mPost([f = mCallbacks.mStopped, reason, message = std::move(message)] {
    if (f) {
      f(reason, message);
    }
  });
}

void PluginBackend::PostReply(uint64_t request, std::string error) {
  mPost([f = mCallbacks.mReply, request, error = std::move(error)] {
    if (f) {
      f(request, std::unexpected(error));
    }
  });
}

}// namespace OpenKneeboard

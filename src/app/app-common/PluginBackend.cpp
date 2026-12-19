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

#include <format>
#include <thread>

#include <okb_plugin_ffi.h>

namespace OpenKneeboard {

namespace {

// The C callbacks' `context`: heap-allocated, freed in `stopped`, or by
// `Start` if the plugin never starts.
struct CallbackContext {
  std::string mID;
  PluginBackend::Post mPost;
  PluginBackend::Callbacks mCallbacks;
};

auto& Context(void* context) { return *static_cast<CallbackContext*>(context); }

void OnPostToPage(void* context, uint64_t page, const char* text, size_t len) {
  auto& ctx = Context(context);
  ctx.mPost([f = ctx.mCallbacks.mPostToPage, page, m = std::string(text, len)] {
    if (f) {
      f(page, m);
    }
  });
}

void OnPostToAllPages(void* context, const char* text, size_t len) {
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
  size_t len) {
  auto& ctx = Context(context);
  std::expected<std::string, std::string> reply {std::string(text, len)};
  if (!ok) {
    reply = std::unexpected(std::move(*reply));
  }
  ctx.mPost([f = ctx.mCallbacks.mReply, request, reply = std::move(reply)] {
    if (f) {
      f(request, reply);
    }
  });
}

void OnStopped(void* context, int32_t reason, const char* text, size_t len) {
  // Nothing calls back after `stopped`.
  const std::unique_ptr<CallbackContext> ctx(&Context(context));
  ctx->mPost(
    [f = ctx->mCallbacks.mStopped, reason, m = std::string(text, len)] {
      if (f) {
        f(reason, m);
      }
    });
}

void OnLog(void* context, int32_t level, const char* text, size_t len) {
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
      if (!mPlugin) {
        PostReply(request, "plugin stopped");
        return;
      }
      const auto result = okb_plugin_page_message(
        mPlugin, page, request, message.data(), message.size());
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
  // Calls `stopped` before returning, if it has not run already.
  okb_plugin_stop(mPlugin);
  mPlugin = nullptr;
}

void PluginBackend::Start() {
  bool stopping {};
  {
    std::unique_lock lock(mMutex);
    stopping = mStopping;
  }
  if (stopping) {
    PostStopped(OKB_PLUGIN_STOP_REQUESTED, "stopped before it started");
    return;
  }

  auto context =
    std::make_unique<CallbackContext>(mSpec.mID, mPost, mCallbacks);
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
    .context = context.get(),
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
    context.release();// now owned by `OnStopped`
    return;
  }
  // No callback runs after a failed start; `context` frees itself.
  {
    std::unique_lock lock(mMutex);
    mStopping = true;
  }
  if (message.empty()) {
    message = "the plugin failed to start";
  }
  dprint.Warning("[plugin {}] failed to start: {}", mSpec.mID, message);
  PostStopped(StopStartFailed, std::move(message));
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

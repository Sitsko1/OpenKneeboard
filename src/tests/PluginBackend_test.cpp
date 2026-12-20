// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/PluginBackend.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <okb_plugin_ffi.h>

using namespace std::chrono_literals;
using OpenKneeboard::PluginBackend;

namespace {

// Stands in for the UI thread: `Post` queues, the test thread drains.
class Harness {
 public:
  using Reply = std::pair<uint64_t, std::expected<std::string, std::string>>;

  Harness() : mHost(okb_plugin_host_create(), &okb_plugin_host_destroy) {}

  ~Harness() {
    if (mBackend) {
      mBackend->Stop();
      DrainUntil([this] { return !mStopped.empty(); });
    }
    EXPECT_FALSE(mCalledOutsideDrain);
  }

  void Start(std::string wasm = OKB_TEST_GUEST_MINIMAL) {
    ASSERT_NE(mHost, nullptr);
    mBackend = PluginBackend::Create(
      mHost.get(),
      {
        .mID = "test",
        .mWasm = wasm,
        .mPermissionsJSON = R"({"UITab":true})",
      },
      [queue = mQueue](std::function<void()> work) {
        std::unique_lock lock(queue->mMutex);
        queue->mWork.push_back(std::move(work));
        queue->mChanged.notify_all();
      },
      {
        .mPostToPage =
          [this](uint64_t page, std::string message) {
            Check();
            mPages.emplace_back(page, std::move(message));
          },
        .mPostToAllPages =
          [this](std::string message) {
            Check();
            mAllPages.push_back(std::move(message));
          },
        .mReply =
          [this](uint64_t request, std::expected<std::string, std::string> r) {
            Check();
            mReplies.emplace_back(request, std::move(r));
          },
        .mStopped =
          [this](int32_t reason, std::string message) {
            Check();
            mRepliesBeforeStopped = mReplies.size();
            mStopped.emplace_back(reason, std::move(message));
          },
      });
  }

  // Runs posted work until `done` holds; false after 5 s without it.
  bool DrainUntil(const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!done()) {
      if (!RunOne(deadline)) {
        return done();
      }
    }
    return true;
  }

  // Runs whatever arrives within `grace`, to catch callbacks that should
  // never come.
  void DrainFor(std::chrono::milliseconds grace) {
    const auto deadline = std::chrono::steady_clock::now() + grace;
    while (RunOne(deadline)) {}
  }

  bool WaitForPostedWork() {
    std::unique_lock lock(mQueue->mMutex);
    return mQueue->mChanged.wait_for(
      lock, 5s, [this] { return !mQueue->mWork.empty(); });
  }

  std::shared_ptr<PluginBackend> mBackend;
  std::vector<std::pair<uint64_t, std::string>> mPages;
  std::vector<std::string> mAllPages;
  std::vector<Reply> mReplies;
  std::vector<std::pair<int32_t, std::string>> mStopped;
  size_t mRepliesBeforeStopped {};

 private:
  struct Queue {
    std::mutex mMutex;
    std::condition_variable mChanged;
    std::deque<std::function<void()>> mWork;
  };

  bool RunOne(std::chrono::steady_clock::time_point deadline) {
    std::function<void()> work;
    {
      std::unique_lock lock(mQueue->mMutex);
      if (!mQueue->mChanged.wait_until(
            lock, deadline, [this] { return !mQueue->mWork.empty(); })) {
        return false;
      }
      work = std::move(mQueue->mWork.front());
      mQueue->mWork.pop_front();
    }
    mDraining = true;
    work();
    mDraining = false;
    return true;
  }

  void Check() {
    if (!mDraining || std::this_thread::get_id() != mTestThread) {
      mCalledOutsideDrain = true;
    }
  }

  // Shared with `Post`, which may outlive a failed test.
  const std::shared_ptr<Queue> mQueue = std::make_shared<Queue>();
  const std::thread::id mTestThread = std::this_thread::get_id();
  bool mDraining = false;
  bool mCalledOutsideDrain = false;
  std::unique_ptr<okb_plugin_host, decltype(&okb_plugin_host_destroy)> mHost;
};

}// namespace

TEST(PluginBackend, EchoReplies) {
  Harness h;
  h.Start();
  h.mBackend->PageMessage(1, 7, "echo:hi");
  ASSERT_TRUE(h.DrainUntil([&] { return !h.mReplies.empty(); }));
  EXPECT_EQ(h.mReplies.front().first, 7);
  EXPECT_EQ(h.mReplies.front().second, "hi");
}

TEST(PluginBackend, PostReachesPages) {
  Harness h;
  h.Start();
  h.mBackend->PageMessage(1, 1, "post:hello");
  ASSERT_TRUE(
    h.DrainUntil([&] { return !h.mAllPages.empty() && !h.mReplies.empty(); }));
  EXPECT_EQ(h.mAllPages, std::vector<std::string> {"hello"});
  EXPECT_TRUE(h.mPages.empty());
}

TEST(PluginBackend, RepliesInOrder) {
  Harness h;
  h.Start();
  for (uint64_t i = 1; i <= 20; ++i) {
    h.mBackend->PageMessage(1, i, std::format("echo:{}", i));
  }
  ASSERT_TRUE(h.DrainUntil([&] { return h.mReplies.size() == 20; }));
  for (uint64_t i = 1; i <= 20; ++i) {
    const auto& [request, reply] = h.mReplies.at(i - 1);
    EXPECT_EQ(request, i);
    EXPECT_EQ(reply, std::to_string(i));
  }
}

TEST(PluginBackend, PanicStopsOnce) {
  Harness h;
  h.Start();
  h.mBackend->PageMessage(1, 1, "panic");
  ASSERT_TRUE(h.DrainUntil([&] { return !h.mStopped.empty(); }));
  EXPECT_EQ(h.mStopped.front().first, OKB_PLUGIN_STOP_TRAP);

  h.mBackend->PageMessage(1, 2, "echo:late");
  ASSERT_TRUE(h.DrainUntil(
    [&] { return !h.mReplies.empty() && h.mReplies.back().first == 2; }));
  EXPECT_EQ(
    h.mReplies.back().second, std::unexpected(std::string {"plugin stopped"}));

  h.mBackend->Stop();
  h.DrainFor(500ms);
  EXPECT_EQ(h.mStopped.size(), 1);
}

TEST(PluginBackend, StopReportsOnce) {
  Harness h;
  h.Start();
  h.mBackend->Stop();
  h.mBackend->Stop();
  // The worker keeps the backend alive until its stop has finished.
  h.mBackend.reset();
  ASSERT_TRUE(h.DrainUntil([&] { return !h.mStopped.empty(); }));
  h.DrainFor(500ms);
  ASSERT_EQ(h.mStopped.size(), 1);
  EXPECT_EQ(h.mStopped.front().first, OKB_PLUGIN_STOP_REQUESTED);
}

TEST(PluginBackend, StartFailureReportsStopped) {
  Harness h;
  h.Start(OKB_TEST_GUEST_MINIMAL ".does-not-exist");
  ASSERT_TRUE(h.DrainUntil([&] { return !h.mStopped.empty(); }));
  h.mBackend->Stop();
  h.DrainFor(500ms);
  ASSERT_EQ(h.mStopped.size(), 1);
  EXPECT_EQ(h.mStopped.front().first, PluginBackend::StopStartFailed);
  EXPECT_FALSE(h.mStopped.front().second.empty());
  EXPECT_TRUE(h.mReplies.empty());
  EXPECT_TRUE(h.mPages.empty());
  EXPECT_TRUE(h.mAllPages.empty());
}

TEST(PluginBackend, CallbacksOnlyThroughPost) {
  Harness h;
  h.Start();
  h.mBackend->PageMessage(1, 1, "echo:queued");
  ASSERT_TRUE(h.WaitForPostedWork());
  // The reply is posted, but nothing has run it yet.
  EXPECT_TRUE(h.mReplies.empty());
  ASSERT_TRUE(h.DrainUntil([&] { return !h.mReplies.empty(); }));
  EXPECT_EQ(h.mReplies.front().second, "queued");
  // ~Harness checks that no callback ran outside a drain, or off this thread.
}

// `stopped` fails what is outstanding; each request still gets one reply,
// before `mStopped`.
TEST(PluginBackend, FaultFailsPendingRequests) {
  Harness h;
  h.Start();
  h.mBackend->PageMessage(1, 1, "spin");// stopped by the CPU budget
  h.mBackend->PageMessage(1, 2, "echo:queued behind spin");
  ASSERT_TRUE(h.DrainUntil([&] { return !h.mStopped.empty(); }));
  h.mBackend->Stop();
  h.DrainFor(500ms);
  ASSERT_EQ(h.mStopped.size(), 1);
  EXPECT_EQ(h.mStopped.front().first, OKB_PLUGIN_STOP_CPU_BUDGET);
  ASSERT_EQ(h.mReplies.size(), 2);
  EXPECT_EQ(h.mRepliesBeforeStopped, 2);
  for (uint64_t i = 1; i <= 2; ++i) {
    EXPECT_EQ(h.mReplies.at(i - 1).first, i);
    EXPECT_FALSE(h.mReplies.at(i - 1).second.has_value());
  }
}

TEST(PluginBackend, StopFailsPendingRequests) {
  Harness h;
  h.Start();
  h.mBackend->PageMessage(1, 1, "spin");
  h.mBackend->PageMessage(1, 2, "echo:queued behind spin");
  h.mBackend->Stop();
  ASSERT_TRUE(h.DrainUntil([&] { return !h.mStopped.empty(); }));
  h.DrainFor(500ms);
  ASSERT_EQ(h.mStopped.size(), 1);
  ASSERT_EQ(h.mReplies.size(), 2);
  EXPECT_EQ(h.mRepliesBeforeStopped, 2);
  for (uint64_t i = 1; i <= 2; ++i) {
    EXPECT_EQ(h.mReplies.at(i - 1).first, i);
    EXPECT_FALSE(h.mReplies.at(i - 1).second.has_value());
  }
}

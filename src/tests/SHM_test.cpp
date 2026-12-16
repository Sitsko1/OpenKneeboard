// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/SHM.hpp>

#include <OpenKneeboard/config.hpp>
#include <OpenKneeboard/version.hpp>

#include <wil/resource.h>

#include <gtest/gtest.h>

#include <okb_ffi.h>

#include <chrono>
#include <future>
#include <memory>
#include <mutex>

using namespace OpenKneeboard;
using namespace std::chrono_literals;

namespace {

class TestReader final : public SHM::Reader {
 public:
  using SHM::Reader::Reader;
  int mSessionChanges {0};

 protected:
  void OnSessionChanged() override { ++mSessionChanges; }
};

constexpr uint64_t GpuA = 1;
constexpr uint64_t GpuB = 2;

// The SHM name includes the full version, including the build number (0 for
// local builds), so only a locally built OpenKneeboard collides with these
// tests.
class SHMTest : public ::testing::Test {
 protected:
  void SetUp() override {
    TestReader probe(SHM::ConsumerKind::Viewer, GpuA);
    if (static_cast<bool>(probe)) {
      GTEST_SKIP()
        << "OpenKneeboard appears to be running; close it to run SHM tests";
    }
  }
};

// Submits a frame with no layers and no handles. Unlike SubmitEmptyFrame(),
// this sets the feeder-attached flag.
void SubmitZeroLayerFrame(SHM::Writer& writer) {
  std::unique_lock lock(writer);
  const auto info = writer.BeginFrame();
  writer.SubmitFrame(info, {}, {}, nullptr, nullptr);
}

void SubmitEmptyFrame(SHM::Writer& writer) {
  std::unique_lock lock(writer);
  writer.SubmitEmptyFrame();
}

}// namespace

TEST_F(SHMTest, NoWriterMeansNoFeeder) {
  // Reader only -> MaybeGet().error() == NoFeeder; bool(reader) == false.
  TestReader reader(SHM::ConsumerKind::Viewer, GpuA);
  EXPECT_FALSE(static_cast<bool>(reader));
  const auto frame = reader.MaybeGet();
  ASSERT_FALSE(frame.has_value());
  EXPECT_EQ(frame.error(), SHM::Frame::Error::NoFeeder);
}

TEST_F(SHMTest, EmptyFrameCharacterization) {
  // Writer(luid 1) + SubmitEmptyFrame(); Reader(Viewer, luid 1).MaybeGet().
  // Observed: NoFeeder, not NoLayers - SubmitEmptyFrame() never sets the
  // feeder-attached flag, so a writer that has only submitted empty frames
  // is indistinguishable from no writer.
  SHM::Writer writer(GpuA);
  ASSERT_TRUE(static_cast<bool>(writer));
  SubmitEmptyFrame(writer);

  TestReader reader(SHM::ConsumerKind::Viewer, GpuA);
  const auto frame = reader.MaybeGet();
  ASSERT_FALSE(frame.has_value());
  EXPECT_EQ(frame.error(), SHM::Frame::Error::NoFeeder);
}

TEST_F(SHMTest, HeartbeatUnderLock) {
  SHM::Writer writer(GpuA);
  ASSERT_TRUE(static_cast<bool>(writer));
  SubmitZeroLayerFrame(writer);
  const auto count = writer.GetFrameCountForMetricsOnly();
  {
    std::unique_lock lock(writer);
    writer.Heartbeat();
    writer.Heartbeat();
  }
  EXPECT_EQ(writer.GetFrameCountForMetricsOnly(), count);
}

TEST_F(SHMTest, GpuMismatchCharacterization) {
  // Writer(luid 1) submits a zero-layer frame (feeder flag set);
  // Reader(Viewer, luid 2).MaybeGet() -> IncorrectGPU. The same reader on
  // luid 1 gets NoLayers: the GPU check comes before the layer-count check.
  SHM::Writer writer(GpuA);
  ASSERT_TRUE(static_cast<bool>(writer));
  SubmitZeroLayerFrame(writer);

  TestReader wrongGpu(SHM::ConsumerKind::Viewer, GpuB);
  const auto mismatch = wrongGpu.MaybeGet();
  ASSERT_FALSE(mismatch.has_value());
  EXPECT_EQ(mismatch.error(), SHM::Frame::Error::IncorrectGPU);

  TestReader rightGpu(SHM::ConsumerKind::Viewer, GpuA);
  const auto match = rightGpu.MaybeGet();
  ASSERT_FALSE(match.has_value());
  EXPECT_EQ(match.error(), SHM::Frame::Error::NoLayers);
}

TEST_F(SHMTest, DetachedWriterMeansNoFeeder) {
  // Writer submits, then Detach() -> reader sees NoFeeder.
  SHM::Writer writer(GpuA);
  ASSERT_TRUE(static_cast<bool>(writer));
  SubmitZeroLayerFrame(writer);

  TestReader reader(SHM::ConsumerKind::Viewer, GpuA);
  ASSERT_TRUE(static_cast<bool>(reader));
  {
    std::unique_lock lock(writer);
    writer.Detach();
  }
  EXPECT_FALSE(static_cast<bool>(reader));
  const auto frame = reader.MaybeGet();
  ASSERT_FALSE(frame.has_value());
  EXPECT_EQ(frame.error(), SHM::Frame::Error::NoFeeder);
}

TEST_F(SHMTest, ReaderNeverBlocksWhileWriterStalled) {
  // Inverts the v1 test that pinned the INFINITE wait (spec Section 2.2 item
  // 1): with the writer's lock held, a reader on another thread still gets
  // 1000 answers in well under 50 ms in total.
  SHM::Writer writer(GpuA);
  ASSERT_TRUE(static_cast<bool>(writer));
  SubmitZeroLayerFrame(writer);
  TestReader reader(SHM::ConsumerKind::Viewer, GpuA);

  writer.lock();
  auto pending = std::async(std::launch::async, [&] {
    const auto start = std::chrono::steady_clock::now();
    std::expected<SHM::Frame, SHM::Frame::Error> last {
      std::unexpect, SHM::Frame::Error::NoFeeder};
    for (int i = 0; i < 1000; ++i) {
      last = reader.MaybeGet();
    }
    return std::pair {std::chrono::steady_clock::now() - start, last.error()};
  });
  const auto status = pending.wait_for(5s);
  writer.unlock();
  ASSERT_EQ(status, std::future_status::ready);
  const auto [elapsed, error] = pending.get();
  EXPECT_LT(elapsed, 50ms);
  EXPECT_EQ(error, SHM::Frame::Error::NoLayers);
}

namespace {
using NamesPtr = std::unique_ptr<OkbShmNames, decltype(&okb_shm_names_free)>;

// The product's v2 names, built by okb-ffi from the same identity as SHM.cpp.
NamesPtr ProductV2Names() {
  return {
    okb_shm_names_new(
      ProjectReverseDomainA,
      Version::Major,
      Version::Minor,
      Version::Patch,
      Version::Build),
    &okb_shm_names_free};
}
}// namespace

TEST_F(SHMTest, WriterPublishesV2) {
  // An okb-ffi v2 reader sees what the C++ writer publishes.
  SHM::Writer writer(GpuA);
  ASSERT_TRUE(static_cast<bool>(writer));
  SubmitZeroLayerFrame(writer);

  const auto names = ProductV2Names();
  ASSERT_NE(names, nullptr);
  const auto reader = okb_shm_reader_new(
    names.get(), static_cast<uint32_t>(SHM::ConsumerKind::Viewer), GpuA, nullptr, nullptr);
  ASSERT_NE(reader, nullptr);
  EXPECT_TRUE(okb_shm_reader_has_feeder(reader));
  OkbFrame out {};
  EXPECT_EQ(okb_shm_reader_maybe_get(reader, &out), OkbSHM_READ_NO_LAYERS);
  okb_shm_reader_free(reader);
}

TEST_F(SHMTest, ReaderReadsV2Frame) {
  // The C++ reader returns the frame an okb-ffi v2 writer published, field for
  // field, with handles duplicated into this process.
  const auto names = ProductV2Names();
  ASSERT_NE(names, nullptr);
  const auto writer = okb_shm_writer_new(names.get(), GpuA);
  ASSERT_NE(writer, nullptr);
  const wil::unique_event texture {CreateEventW(nullptr, FALSE, FALSE, nullptr)};
  const wil::unique_event fence {CreateEventW(nullptr, FALSE, FALSE, nullptr)};

  OkbConfig config {};
  config.global_input_layer_id = 42;
  config.texture_size = {.width = 64, .height = 32};
  OkbLayerConfig layers[2] {};
  layers[0].layer_id = 7;
  layers[1].layer_id = 9;
  layers[1].vr_enabled = OkbCBool_TRUE;
  const auto info = okb_shm_writer_begin_frame(writer);
  okb_shm_writer_submit_frame(
    writer,
    info,
    &config,
    layers,
    std::size(layers),
    reinterpret_cast<uintptr_t>(texture.get()),
    reinterpret_cast<uintptr_t>(fence.get()));

  TestReader reader(SHM::ConsumerKind::Viewer, GpuA);
  ASSERT_TRUE(static_cast<bool>(reader));
  const auto frame = reader.MaybeGet();
  ASSERT_TRUE(frame.has_value()) << static_cast<int>(frame.error());
  EXPECT_EQ(reader.mSessionChanges, 1);
  EXPECT_EQ(frame->mConfig.mGlobalInputLayerID, 42);
  EXPECT_EQ(frame->mConfig.mTextureSize, (PixelSize {64, 32}));
  ASSERT_EQ(frame->mLayers.size(), 2);
  EXPECT_EQ(frame->mLayers[0].mLayerID, 7);
  EXPECT_EQ(frame->mLayers[1].mLayerID, 9);
  EXPECT_TRUE(frame->mLayers[1].mVREnabled);
  EXPECT_EQ(frame->mFenceIn, info.fence_out);
  EXPECT_EQ(frame->mIndex, info.texture_index);
  // Duplicated into this process, so distinct from the writer's handles.
  EXPECT_NE(frame->mTexture, nullptr);
  EXPECT_NE(frame->mFence, nullptr);
  EXPECT_NE(frame->mTexture, texture.get());
  EXPECT_NE(frame->mFence, fence.get());

  okb_shm_writer_free(writer);
  EXPECT_FALSE(static_cast<bool>(reader));
}

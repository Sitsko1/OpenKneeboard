// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include "SHM/WriterState.hpp"

#include <OpenKneeboard/SHM.hpp>
#include <OpenKneeboard/SHM/ActiveConsumers.hpp>
#include <OpenKneeboard/SHM/Wire.hpp>
#include <OpenKneeboard/StateMachine.hpp>

#include <OpenKneeboard/bitflags.hpp>
#include <OpenKneeboard/config.hpp>
#include <OpenKneeboard/dprint.hpp>
#include <OpenKneeboard/tracing.hpp>
#include <OpenKneeboard/version.hpp>

#include <Windows.h>

#include <okb_ffi.h>

#include <bit>
#include <cstring>
#include <memory>
#include <mutex>
#include <random>

#include <processthreadsapi.h>

namespace OpenKneeboard::SHM {

using namespace Wire;

uint64_t Wire::CreateSessionID() {
  std::random_device randDevice;
  std::uniform_int_distribution<uint32_t> randDist;
  return (static_cast<uint64_t>(GetCurrentProcessId()) << 32)
    | randDist(randDevice);
}

// The C++ structs are the wire payload okb-ffi copies; SHMLayout_test pins the
// layout of both sides.
static_assert(sizeof(Config) == sizeof(OkbConfig));
static_assert(sizeof(LayerConfig) == sizeof(OkbLayerConfig));
static_assert(MaxViewCount == OkbMAX_VIEW_COUNT);

// As `Wire::FixedSizeHandle`: zero-extended to 64 bits, truncated back.
static uint64_t ToWire(HANDLE h) { return std::bit_cast<uintptr_t>(h); }
static HANDLE FromWire(uint64_t h) {
  return std::bit_cast<HANDLE>(static_cast<uintptr_t>(h));
}

// The v2 names (frames mapping `-v2`, no mutex), from okb-ffi.
static std::unique_ptr<OkbShmNames, decltype(&okb_shm_names_free)> V2Names() {
  return {
    okb_shm_names_new(
      ProjectReverseDomainA,
      Version::Major,
      Version::Minor,
      Version::Patch,
      Version::Build),
    &okb_shm_names_free};
}

// okb-ffi handles are single-threaded by contract; the writer is used from
// several threads, but only under `mMutex` (the app's `std::unique_lock`), so
// never concurrently.
class Writer::Impl {
 public:
  std::unique_ptr<OkbShmWriter, decltype(&okb_shm_writer_free)> mWriter {
    nullptr, &okb_shm_writer_free};
  // In-process only: v2 has no cross-process lock, and readers never wait.
  std::mutex mMutex;
  WriterStateMachine mState;

  template <State in, State out>
  void Transition(
    const std::source_location& loc = std::source_location::current()) {
    mState.template Transition<in, out>(loc);
  }
};

Writer::Writer(uint64_t gpuLUID) {
  dprint(L"Initializing SHM writer");
  const auto names = V2Names();
  if (!names) {
    return;
  }
  auto impl = std::make_shared<Impl>();
  impl->mWriter.reset(okb_shm_writer_new(names.get(), gpuLUID));
  if (!impl->mWriter) {
    dprint("okb_shm_writer_new failed");
    return;
  }
  p = std::move(impl);
  dprint("Writer initialized.");
}

void Writer::Detach() {
  const auto transitions =
    make_scoped_state_transitions<State::Locked, State::Detaching, State::Locked>(
      p);
  okb_shm_writer_detach(p->mWriter.get());
  dprint("Writer::Detach()");
}

Writer::~Writer() {
  if (!p) {
    return;
  }
  std::unique_lock lock(*this);
  this->Detach();
}

void Writer::SubmitEmptyFrame() {
  const auto transitions = make_scoped_state_transitions<
    State::Locked,
    State::SubmittingEmptyFrame,
    State::Locked>(p);
  okb_shm_writer_submit_empty_frame(p->mWriter.get());
}

uint64_t Writer::GetFrameCountForMetricsOnly() const {
  return okb_shm_writer_frame_count(p->mWriter.get());
}

Writer::NextFrameInfo Writer::BeginFrame() noexcept {
  p->Transition<State::Locked, State::FrameInProgress>();
  const auto info = okb_shm_writer_begin_frame(p->mWriter.get());
  return NextFrameInfo {
    .mTextureIndex = info.texture_index,
    .mFenceOut = info.fence_out,
  };
}

void Writer::SubmitFrame(
  const NextFrameInfo& info,
  const Config& config,
  const std::vector<LayerConfig>& layers,
  HANDLE texture,
  HANDLE fence) {
  if (!p) {
    throw std::logic_error("Attempted to update invalid SHM");
  }

  const auto transitions = make_scoped_state_transitions<
    State::FrameInProgress,
    State::SubmittingFrame,
    State::Locked>(p);

  if (layers.size() > MaxViewCount) [[unlikely]] {
    fatal(
      "Asked to publish {} layers, but max is {}", layers.size(), MaxViewCount);
  }

  okb_shm_writer_submit_frame(
    p->mWriter.get(),
    OkbNextFrameInfo {
      .texture_index = info.mTextureIndex,
      .fence_out = info.mFenceOut,
    },
    reinterpret_cast<const OkbConfig*>(&config),
    reinterpret_cast<const OkbLayerConfig*>(layers.data()),
    layers.size(),
    ToWire(texture),
    ToWire(fence));
}

void Writer::lock() {
  p->Transition<State::Unlocked, State::TryLock>();
  p->mMutex.lock();
  p->Transition<State::TryLock, State::Locked>();
}

bool Writer::try_lock() {
  p->Transition<State::Unlocked, State::TryLock>();
  if (!p->mMutex.try_lock()) {
    p->Transition<State::TryLock, State::Unlocked>();
    return false;
  }
  p->Transition<State::TryLock, State::Locked>();
  return true;
}

void Writer::unlock() {
  p->Transition<State::Locked, State::Unlocked>();
  p->mMutex.unlock();
}

Writer::operator bool() const { return (bool)p; }

class Reader::Impl {
 public:
  std::unique_ptr<OkbShmReader, decltype(&okb_shm_reader_free)> mReader {
    nullptr, &okb_shm_reader_free};
  // Set by okb-ffi inside `okb_shm_reader_maybe_get`; `OnSessionChanged()` runs
  // once that returns, so it may throw.
  bool mSessionChanged {false};

  static void OnSessionChanged(void* ctx) {
    static_cast<Impl*>(ctx)->mSessionChanged = true;
  }
};

Reader::Reader(const ConsumerKind kind, const uint64_t gpuLUID) {
  OPENKNEEBOARD_TraceLoggingScope("SHM::Reader::Reader()");
  dprint(L"Initializing SHM reader");
  const auto names = V2Names();
  if (!names) {
    return;
  }
  auto impl = std::make_shared<Impl>();
  impl->mReader.reset(okb_shm_reader_new(
    names.get(),
    static_cast<uint32_t>(kind),
    gpuLUID,
    &Impl::OnSessionChanged,
    impl.get()));
  if (!impl->mReader) {
    dprint("okb_shm_reader_new failed");
    return;
  }
  p = std::move(impl);
  dprint("Reader initialized.");
}

Reader::~Reader() { OPENKNEEBOARD_TraceLoggingScope("SHM::Reader::~Reader()"); }

Reader::operator bool() const {
  return p && okb_shm_reader_has_feeder(p->mReader.get());
}

// Never waits: okb-ffi does a bounded amount of work and returns.
std::expected<Frame, Frame::Error> Reader::MaybeGet() {
  OPENKNEEBOARD_TraceLoggingScopedActivity(
    activity, "SHM::Reader::MaybeGetUncached()");
  if (!p) {
    return std::unexpected {Frame::Error::NoFeeder};
  }

  OkbFrame raw;
  p->mSessionChanged = false;
  const auto result = okb_shm_reader_maybe_get(p->mReader.get(), &raw);
  if (result < 0) {
    // DuplicateHandle failed; v1 threw from `winrt::check_bool`.
    winrt::throw_hresult(HRESULT_FROM_WIN32(static_cast<DWORD>(-result)));
  }
  if (p->mSessionChanged) {
    this->OnSessionChanged();
  }

  switch (result) {
    case OkbSHM_READ_OK:
      break;
    case OkbSHM_READ_INCORRECT_GPU:
      activity.StopWithResult("incorrect_gpu");
      return std::unexpected {Frame::Error::IncorrectGPU};
    case OkbSHM_READ_NO_FEEDER:
      return std::unexpected {Frame::Error::NoFeeder};
    case OkbSHM_READ_NO_LAYERS:
      return std::unexpected {Frame::Error::NoLayers};
    case OkbSHM_READ_UNUSABLE_HANDLES:
      return std::unexpected {Frame::Error::UnusableHandles};
    case OkbSHM_READ_TORN:
      return std::unexpected {Frame::Error::Torn};
    default:
      fatal("Unexpected okb_shm_reader_maybe_get result: {}", result);
  }

  Frame frame {
    .mTexture = FromWire(raw.texture),
    .mFence = FromWire(raw.fence),
    .mFenceIn = raw.fence_in,
    .mIndex = raw.index,
  };
  std::memcpy(&frame.mConfig, &raw.config, sizeof(Config));
  const auto layers = reinterpret_cast<const LayerConfig*>(raw.layers);
  frame.mLayers = {layers, layers + raw.layer_count};
  return frame;
}

uint64_t Reader::GetFrameCountForMetricsOnly() const {
  if (!p) {
    return {};
  }
  return okb_shm_reader_frame_count(p->mReader.get());
}

// ponytail: v1 wire definitions, still declared by SHM/Wire.hpp for
// SHMLayout_test; Task 5 deletes them with the v1 format.
bool SharedData::HaveFeeder() const {
  return (mMagic == *reinterpret_cast<const uint64_t*>(Magic.data()))
    && ((mFlags & HeaderFlags::FEEDER_ATTACHED)
        == HeaderFlags::FEEDER_ATTACHED);
}

}// namespace OpenKneeboard::SHM

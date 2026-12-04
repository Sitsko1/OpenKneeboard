# Phase 2a: Lock-Free SHM Wire Format v2 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Reading a kneeboard frame never blocks the game. The SHM moves to a lock-free wire format v2, written and read only by the Rust `okb-shm` crate. Every C++ consumer (the app's writer, the C++ OpenXR layer, the SteamVR overlay, the viewers) uses it through `okb-ffi`, and the v1 mutex format is deleted.

**Architecture:**
- **`okb-shm::v2`:** a new header plus 3 slots. The writer fills a slot, then publishes it with one atomic store of the slot's sequence number, then the header's latest-slot index. The reader loads the latest index, copies that slot, and checks the slot's sequence number before and after the copy. A torn read returns an error and never retries. No mutex, no wait, no loop.
- **C++ wrappers:** C++ `SHM::Writer` and the C++ `SHM::Reader` base class keep their public API, but their implementations become thin wrappers over `okb-ffi`. `InterprocessRenderer`, the D3D11/D3D12/Vulkan reader subclasses, `SteamVRKneeboard` and the viewers don't change.
- **Rust layer:** `okb-xr-layer` uses `okb_shm::v2` directly.
- **Build:** `okb-ffi` becomes a product library, built for both bitnesses.

**Tech Stack:** Rust 1.99.1 (`okb-shm`, `okb-ffi`, cbindgen 0.29.4), `windows-sys`, Corrosion, CMake + MSVC, GoogleTest.

**Spec:** `docs/superpowers/specs/2026-11-22-rust-port-plugins-passthrough-design.md` (2.2 problem 1, 4.1 "SHM migration", 4.2 R1, 5 "Phase 2", including the owner's 2026-12-02 decisions, 6 "SHM wire format: versioned").

## Global Constraints

- **R1 (CPU side) is the point:** nothing on the reader path may wait, sleep, spin or retry. `maybe_get` does a bounded amount of work and returns.
- **Behavior otherwise unchanged:** same frame contents (`Config`, `LayerConfig`, texture and fence handles, `fence_in`), same session semantics (`OnSessionChanged` on a new writer session), same `DuplicateHandle` from the feeder process, same `Frame::Error` values plus one new: `Torn`, a frame overwritten while being read. The C++ readers treat `Torn` like `NoFeeder` for this frame.
- **GPU waits are out of scope** (R1 GPU side is Phase 2b), and so are R2–R5. The C++ layer gets only the v2 reader (owner decision).
- **Wire v2 (my call, within spec 4.1 and 7):**
  - **A new mapping name:** v1 names plus a `-v2` suffix, so readers and writers from older releases find nothing, and show no overlay instead of crashing (spec 6).
  - **Header:** `magic = "OKBshmV2"` (LE `u64`), `version = 2`, `gpu_luid`, `session_id`, `feeder_process_id`, `flags` (`FEEDER_ATTACHED`), `heartbeat_ns` (steady-clock ns, stamped on every submit; Phase 2c adds the periodic stamping and the watchdog), `frame_number`, and `latest: AtomicU32` (slot index, or `u32::MAX` for none).
  - **Three slots**, each `{ seq: AtomicU64, frame: Frame }`. `Frame` is the v1 payload unchanged.
  - **All atomics** are 8-byte aligned and lock-free on both x86_64 and i686 (`AtomicU64` uses `cmpxchg8b` on i686). Const-assert the size and offsets, identical on both targets.
- **Write protocol:**
  1. Pick slot `(latest + 1) % 3`.
  2. Store `seq = odd` (Release).
  3. Write the frame.
  4. Store `seq = even, new` (Release).
  5. Store `latest = slot` (Release).
  6. Update `frame_number` and `heartbeat_ns`.
- **Read protocol:**
  1. Load `latest` (Acquire).
  2. Load `seq1` (Acquire). If odd, return `Torn`.
  3. Copy the frame.
  4. Fence (Acquire), then load `seq2`. If `seq1 != seq2`, return `Torn`.
  5. Validate magic, version and `FEEDER_ATTACHED`, and dedupe by session as v1 does.
- **Writer locking:** `SHM::Writer::lock`/`try_lock`/`unlock` stay (the app uses them for in-process serialization), now backed by an in-process `std::mutex`. Nothing crosses processes.
- **No long-term dual format** (spec 4.1): v1 Rust code, v1 C++ code, `layout/shm-v1.json` and the v1 parity tests are deleted in Task 5. v1 and v2 coexist only between Tasks 1 and 4.
- **`unsafe`** only in `okb-shm/src/win32.rs`, the v2 mapping and slot-copy code, and `okb-ffi`, each block with `// SAFETY:`. Both bitnesses build; `cargo clippy --all-targets` (x86_64 and i686) and `cargo fmt --check` are clean. US English.

## Review Focus

1. **The app is killed in the middle of a write** (slot `seq` left odd). The reader must report `Torn` for that slot and keep working once the app restarts with a new session. It must not wedge. Pinned by `writer_killed_mid_write_does_not_wedge_reader` (Task 2, cross-process).
2. **The app is suspended in the middle of a write** (the v1 equivalent hangs the game forever). `maybe_get` must return within a bounded time: 1000 calls in under 50 ms in total, generous for CI. This replaces the v1 test that pinned the infinite wait. Pinned by `reader_never_blocks_while_writer_stalled` (Task 2).
3. **A writer laps a slow reader** (it writes 3 or more frames while one copy is in progress): `Torn`, never a mixed frame. Pinned by `concurrent_stress_never_yields_mixed_frame` (Task 2): a writer thread writes frames whose fields all equal one counter, and the reader asserts every frame it accepts is uniform.
4. **A 32-bit game reads a 64-bit app's SHM:** offsets and atomics must match across bitness. Pinned by the const layout asserts on both targets, plus `v2_layout_identical_x86_x64` (Task 1, run under `--target i686-pc-windows-msvc` in CI), plus a 32-bit C++ test reading a 64-bit-written mapping (Task 4).
5. **An old OpenKneeboard release is installed next to the new one,** with the old app or old layers. Neither side may crash or show garbage. Pinned by the new mapping name (Task 1) and `v1_names_and_v2_names_differ` (Task 1). The real check is the Task 6 hardware item.

---

### Task 1: v2 wire format and names

**Files:**
- Create: `rust/crates/okb-shm/src/v2/mod.rs`, `src/v2/wire.rs`
- Modify: `rust/crates/okb-shm/src/lib.rs` (`pub mod v2`), `src/names.rs` (add `v2` names)
- Create: `docs/internals/shm-v2.md` (the format and the two protocols, with a diagram of header plus slots)

**Interfaces:**
- Produces:
  ```rust
  pub mod v2 {
      pub const MAGIC: u64;          // u64::from_le_bytes(*b"OKBshmV2")
      pub const VERSION: u32 = 2;
      pub const NO_SLOT: u32 = u32::MAX;
      // Every field a writer changes while readers may look is atomic (a writer restarts or detaches at any time).
      #[repr(C, align(8))] pub struct Header { pub magic: AtomicU64, pub version: AtomicU32, pub flags: AtomicU32 /* HeaderFlags bits */,
          pub gpu_luid: AtomicU64, pub session_id: AtomicU64, pub feeder_process_id: AtomicU32, pub latest: AtomicU32,
          pub frame_number: AtomicU64, pub heartbeat_ns: AtomicI64 }
      // A new writer stores gpu_luid, session_id, feeder_process_id, version and magic, then sets FEEDER_ATTACHED last (Release);
      // readers check FEEDER_ATTACHED first (Acquire).
      #[repr(C, align(8))] pub struct Slot { pub seq: AtomicU64, pub frame: crate::wire::Frame }
      #[repr(C, align(8))] pub struct SharedData { pub header: Header, pub slots: [Slot; SWAPCHAIN_LENGTH] }
      pub const SHM_SIZE: usize;     // const-asserted == size_of::<SharedData>() on both targets
  }
  // names.rs
  impl Names { pub fn v2(&self) -> Names }   // same names + "-v2" suffix on the mapping (no mutex name in v2)
  ```

- [ ] **Step 1: Write failing tests:** `v2_layout_identical_x86_x64` (const offsets of every field and the total size), `atomics_are_lock_free` (`AtomicU64`/`AtomicU32`/`AtomicI64` `is_lock_free` on the build target, run on both targets), `v1_names_and_v2_names_differ`.
- [ ] **Step 2: Run** `cargo nextest run -p okb-shm v2` on both targets. Expected: FAIL.
- [ ] **Step 3: Implement** the types and names, and write `docs/internals/shm-v2.md`.
- [ ] **Step 4: Run Step 2's command.** Expected: PASS on both targets.
- [ ] **Step 5: Commit:** `feat(okb-shm): SHM wire format v2 layout`.

### Task 2: v2 writer and reader (lock-free)

**Files:**
- Create: `rust/crates/okb-shm/src/v2/writer.rs`, `src/v2/reader.rs`, `src/v2/tests.rs`, `rust/crates/okb-shm/tests/v2_cross_process.rs` (spawns a helper writer process: `src/bin/okb-shm-test-writer.rs`, test-only)

**Interfaces:**
- Consumes: Task 1 types; the existing `win32.rs` mapping and handle helpers, and `active_consumers` (unchanged).
- Produces:
  ```rust
  pub struct Writer;   // v2::Writer: no lock methods
  impl Writer {
      pub fn new(names: &Names, gpu_luid: u64) -> Option<Self>;   // names already v2
      pub fn begin_frame(&mut self) -> NextFrameInfo;              // same as v1: texture index and fence-out value
      pub fn submit_frame(&mut self, info: &NextFrameInfo, config: &Config, layers: &[LayerConfig], texture: HANDLE, fence: HANDLE);
      pub fn submit_empty_frame(&mut self);
      pub fn detach(&mut self);                                    // clears FEEDER_ATTACHED and sets latest = NO_SLOT
      pub fn frame_count(&self) -> u64;
  }
  pub enum ReadError { Frame(FrameError), DuplicateHandle(io::Error) }   // FrameError gains `Torn`
  pub struct Reader<F: FnMut()>;
  impl<F: FnMut()> Reader<F> {
      pub fn new(names: &Names, kind: ConsumerKind, gpu_luid: u64, on_session_changed: F) -> Option<Self>;
      pub fn has_feeder(&self) -> bool;
      pub fn maybe_get(&mut self) -> Result<Frame, ReadError>;     // the protocol in Global Constraints; never waits
      pub fn frame_count(&self) -> u64;
  }
  ```
- **Port, don't redesign:** everything except the locking (session handling, handle duplication, the `IncorrectGpu`/`NoLayers`/`UnusableHandles` checks, active-consumer stamping) is ported from v1 `reader.rs`/`writer.rs` in the same order.

- [ ] **Step 1: Write failing tests.**
  - In `v2/tests.rs`: `round_trip_single_frame`, `latest_slot_wins`, `session_change_fires_callback_once`, `detach_means_no_feeder`, `odd_seq_reads_as_torn`, and `seq_change_during_copy_reads_as_torn` (inject the change through a test hook between the copy and the second load).
  - `reader_never_blocks_while_writer_stalled`: the writer parks forever with `seq` odd; assert 1000 `maybe_get` calls take under 50 ms in total and all return `Torn`.
  - `concurrent_stress_never_yields_mixed_frame`: 2 s of a writer thread against a reader thread; assert at least 1000 accepted frames, every one uniform.
  - In `tests/v2_cross_process.rs`: `cross_process_round_trip` and `writer_killed_mid_write_does_not_wedge_reader` (kill the helper while `seq` is odd, start a new helper, and assert frames resume with a new session).
- [ ] **Step 2: Run** `cargo nextest run -p okb-shm` on both targets. Expected: the new tests FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run Step 2's command**, plus clippy and fmt. Expected: PASS and clean.
- [ ] **Step 5: Commit:** `feat(okb-shm): lock-free v2 writer and reader`.

### Task 3: `okb-ffi` v2 API, built as a product library

**Files:**
- Modify: `rust/crates/okb-ffi/src/lib.rs`, `include/okb_ffi.h` (regenerated by cbindgen, as today), `third-party/corrosion.cmake` (drop `EXCLUDE_FROM_ALL` for `okb_ffi`; build it in the 32-bit sub-build too), `src/lib/CMakeLists.txt` (the SHM library links `okb_ffi`)

**Interfaces:**
- Produces C functions (the existing names, v2 behind them): `okb_shm_names_new/free`, `okb_shm_writer_new/free/begin_frame/submit_frame/submit_empty_frame/detach/frame_count`, `okb_shm_reader_new/free/has_feeder/maybe_get/frame_count`.
  - `okb_shm_writer_lock`, `okb_shm_writer_try_lock` and `okb_shm_writer_unlock` are **removed**.
  - `okb_shm_reader_maybe_get` returns a result code with a `TORN` value added.
  - The session-changed callback is a C function pointer plus a `void*` context, as today.
  - `okb_shm_names_new` returns v2 names.
- [ ] **Step 1: Write failing tests.** `okb-ffi` Rust tests round-trip through the C ABI: `ffi_round_trip`, `ffi_torn_maps_to_code`, `ffi_session_callback_invoked`.
- [ ] **Step 2: Run** `cargo nextest run -p okb-ffi`. Expected: FAIL.
- [ ] **Step 3: Implement.** Regenerate the header, and change CMake so the product links `okb_ffi` at both bitnesses (`cmake --build build-tests` builds both, and `dumpbin /dependents` shows no new runtime DLLs).
- [ ] **Step 4: Run Step 2's command**, plus a full `cmake --build build-tests --config RelWithDebInfo --parallel`. Expected: PASS, and both bitnesses build.
- [ ] **Step 5: Commit:** `feat(okb-ffi): v2 SHM API, linked into the product`.

### Task 4: Switch every consumer to v2

**Files:**
- Modify: `src/lib/SHM.cpp` (`SHM::Writer::Impl` and `SHM::Reader::Impl` become wrappers over `okb-ffi`; the writer's lock methods use an in-process `std::mutex`; remove the named mutex), `src/lib/include/OpenKneeboard/SHM.hpp` (add `Frame::Error::Torn`), the C++ readers' `Torn` handling where `Frame::Error` is switched on (the injectables, `SteamVRKneeboard`, the viewers), and `rust/crates/okb-xr-layer` (use `okb_shm::v2::Reader` and v2 names; treat `Torn` as "no frame this time", like `NoFeeder`)
- Test: `src/tests/SHM_test.cpp` (port to v2 through the C++ API), and new `src/tests/SHMBitness_test.cpp` (a 32-bit test reads what a 64-bit writer wrote, through a helper process from the other bitness)

**Interfaces:**
- Consumes: Task 3's C API.
- C++ public API: unchanged except `Frame::Error::Torn`. `InterprocessRenderer` compiles unchanged.
- [ ] **Step 1: Write failing tests.** The `SHMTest.*` cases port to v2. Invert the infinite-wait test: `SHMTest.ReaderNeverBlocksWhileWriterStalled`. Add `SHMBitness.Reads64BitWriterFrom32Bit`. The layer harness parity scripts (`RustLayerParity.*`, `CppLayer*`) must still pass, unchanged, now on v2.
- [ ] **Step 2: Run** the full `ctest -C RelWithDebInfo` with `OKB_REQUIRE_{D3D11,D3D12,VULKAN}_HARNESS=1` (Vulkan locally). Expected: the new tests FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run Step 2's command** and `cargo nextest run --workspace` on both targets. Expected: all PASS.
- [ ] **Step 5: Commit:** `feat: every SHM consumer uses the lock-free v2 format`.

### Task 5: Delete v1

**Files:**
- Delete: v1 `okb-shm/src/{reader,writer,wire}.rs` parts that only v1 uses (keep the shared payload types in `wire.rs`; move them under `v2` if cleaner), `layout/shm-v1.json`, `tests/layout.rs` (v1), and the v1 parity tests (`src/tests/SHMParity_test.cpp`, `SHMLayout_test.cpp` if v1-only). Also the C++ v1 code left in `SHM.cpp`.
- Modify: `docs/internals/rust-port-parity-contract.md` (the SHM unit of parity is replaced by v2's own tests; say why), `src/tests/CMakeLists.txt`
- [ ] **Step 1: Delete.** `rg -n "NamedMutex|shm-v1|SharedData::Frame" rust src` must show no v1 users left.
- [ ] **Step 2: Verify the whole build.** Full CMake build, `ctest -C RelWithDebInfo` (also with the REQUIRE variables), `cargo nextest run --workspace` (both targets), clippy (both targets), fmt. Expected: all green.
- [ ] **Step 3: Commit:** `refactor: delete the v1 SHM format`.

### Task 6: Docs and the hardware check

**Files:**
- Modify: `docs/internals/rust-openxr-layer.md` (a Phase 2a checklist block)

- [ ] **Step 1: Docs.** Phase 2a checklist block, run with the dev build:
  - the app with the C++ layer and with the Rust layer, on `hello_xr` D3D11, D3D12 and Vulkan2;
  - the SteamVR overlay, if SteamVR is available;
  - one viewer tool (`viewer-d3d11`);
  - kill the app mid-session (the game keeps running, the kneeboard disappears, and it returns on restart);
  - an older installed OpenKneeboard release next to the dev build: no crash, no overlay from the mismatched side.
- [ ] **Step 2: Commit:** `docs: Phase 2a checklist`.
- [ ] **Step 3: Hardware test** (needs the owner in the headset). Record the results under "Results".

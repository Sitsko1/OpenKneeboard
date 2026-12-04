# SHM wire format v2 (lock-free)

The app (writer) publishes kneeboard frames to in-game consumers (readers) through one
named mapping. v2 replaces v1's cross-process mutex with a sequence-lock, so a reader never
waits. Code: `rust/crates/okb-shm/src/v2/`.

## Names

The frames mapping is the v1 name plus `-v2` (`<reverse-domain>/<ver>-s<size>-v2`), so
releases that speak v1 find nothing and show no overlay. There is no mutex.
`ActiveConsumers` is unchanged.

## Layout

All header fields and `seq` are atomics, 8-byte aligned, lock-free on x86_64 and i686; offsets and size are
identical on both and const-asserted.

```
SharedData
+--------------------------------------------------------------+
| Header (56 bytes)                                            |
|  0  magic: u64 "OKBshmV2"      8  version: u32 = 2           |
| 12  flags: u32 (FEEDER_ATTACHED = 1)                         |
| 16  gpu_luid: u64             24  session_id: u64            |
| 32  feeder_process_id: u32    36  latest: u32 (slot | MAX)   |
| 40  frame_number: u64         48  heartbeat_ns: i64          |
+--------------------------------------------------------------+
| Slot 0 (1528 bytes)                                          |
|  0  seq: u64                                                 |
|  8  data (SlotData, 1520 bytes):                             |
|      8  frame_number: u64     16  session_id: u64            |
|     24  gpu_luid: u64         32  feeder_process_id: u32     |
|     36  padding: [u8; 4]      40  frame: Frame (v1 payload)  |
| Slot 1: ...                                                  |
| Slot 2: ...                                                  |
+--------------------------------------------------------------+
SHM_SIZE = 4640
```

The header's `gpu_luid`, `session_id` and `feeder_process_id` are for diagnostics only.
Readers use the copies in the slot, which the seqlock keeps paired with the frame they
describe, even when a new writer starts while a reader is mid-read.

## Attach protocol (writer)

There is exactly one writer per mapping name. This is assumed, not enforced: two concurrent
writers on one name are unsupported and may produce mixed frames. After attaching, the writer
re-asserts `FEEDER_ATTACHED` (Release `fetch_or`) on every submit, after `latest` is stored.

Store `gpu_luid`, `session_id`, `feeder_process_id`, `version`, `magic`, then set
`FEEDER_ATTACHED` in `flags` last (Release). Readers check `FEEDER_ATTACHED` first (Acquire).

## Write protocol (seqlock)

1. Pick the slot: `latest == NO_SLOT` gives slot 0, else `(latest + 1) % SLOT_COUNT`.
2. `seq.store(odd, Relaxed)`, then `fence(Release)`. The fence keeps the frame writes from
   being reordered before the odd store (a Release store alone would not).
3. Write the slot's `data`: the frame, its `frame_number` (header `frame_number + 1`), and the
   writer's `session_id`, `gpu_luid` and `feeder_process_id`.
4. `seq.store(even_new, Release)`.
5. `latest.store(slot, Release)`.
6. Update the header `frame_number` (metrics, `frame_count`) and `heartbeat_ns`.

## Read protocol (never waits)

1. `FEEDER_ATTACHED` in `flags` (Acquire), then magic and version; otherwise `NoFeeder`.
2. `latest.load(Acquire)`; `NO_SLOT` means `NoFeeder` (detached since step 1).
3. `s1 = seq.load(Acquire)`; odd means `Torn`.
4. Copy the slot's `data` with one `ptr::read_volatile` into `MaybeUninit`. This is a
   deliberate racy copy (the writer may be overwriting it); `seq` validates it and a torn copy
   is discarded without being inspected.
5. `fence(Acquire)`, then `s2 = seq.load(Relaxed)`; `s1 != s2` means `Torn`.
6. From the copy only, as v1 does from its locked header: detect a session change
   (`on_session_changed`), duplicate handles from `feeder_process_id`, check `gpu_luid`
   (`IncorrectGpu`), then `NoLayers` and `UnusableHandles`.

The texture index (`Frame::index`) is the copied slot `frame_number % 2`, as v1 computes it
from its header; the header `frame_number` may already belong to a newer frame.

Readers never target the slot being written (odd `seq`): `latest` only moves after the slot
is complete. A stalled or killed writer leaves readers on the last complete frame; a
restarted writer (new session) overwrites any slot left odd.

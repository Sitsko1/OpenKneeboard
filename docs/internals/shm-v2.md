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
| Slot 0 (1504 bytes)                                          |
|  0  seq: u64                                                 |
|  8  data: frame_number: u64, frame: Frame (v1 payload)       |
| Slot 1: ...                                                  |
| Slot 2: ...                                                  |
+--------------------------------------------------------------+
SHM_SIZE = 4568
```

## Attach protocol (writer)

Store `gpu_luid`, `session_id`, `feeder_process_id`, `version`, `magic`, then set
`FEEDER_ATTACHED` in `flags` last (Release). Readers check `FEEDER_ATTACHED` first (Acquire).

## Write protocol (seqlock)

1. Pick the slot: `latest == NO_SLOT` gives slot 0, else `(latest + 1) % SLOT_COUNT`.
2. `seq.store(odd, Relaxed)`, then `fence(Release)`. The fence keeps the frame writes from
   being reordered before the odd store (a Release store alone would not).
3. Write the slot's `data`: the frame and its `frame_number` (header `frame_number + 1`).
4. `seq.store(even_new, Release)`.
5. `latest.store(slot, Release)`.
6. Update the header `frame_number` (metrics, `frame_count`) and `heartbeat_ns`.

## Read protocol (never waits)

1. `latest.load(Acquire)`.
2. `s1 = seq.load(Acquire)`; odd means `Torn`.
3. Copy the slot's `data` (frame and `frame_number`) with one `ptr::read_volatile` into
   `MaybeUninit`. This is a deliberate racy copy (the writer may be overwriting it); `seq`
   validates it and a torn copy is discarded without being inspected.
4. `fence(Acquire)`, then `s2 = seq.load(Relaxed)`; `s1 != s2` means `Torn`.
5. Validate magic, version and `FEEDER_ATTACHED`; dedupe by session as v1 does.

The texture index (`Frame::index`) is the copied slot `frame_number % 2`, as v1 computes it
from its header; the header `frame_number` may already belong to a newer frame.

A writer killed mid-write leaves `seq` odd: that slot reads as `Torn` until a restarted
writer (new session) overwrites it.

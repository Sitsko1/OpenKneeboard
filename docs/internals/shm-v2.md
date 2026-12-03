# SHM wire format v2 (lock-free)

The app (writer) publishes kneeboard frames to in-game consumers (readers) through one
named mapping. v2 replaces v1's cross-process mutex with a sequence-lock, so a reader never
waits. Code: `rust/crates/okb-shm/src/v2/`.

## Names

The frames mapping is the v1 name plus `-v2` (`<reverse-domain>/<ver>-s<size>-v2`), so
releases that speak v1 find nothing and show no overlay. There is no mutex.
`ActiveConsumers` is unchanged.

## Layout

All fields are atomics, 8-byte aligned, lock-free on x86_64 and i686; offsets and size are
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
| Slot 0: seq: u64, frame: Frame (v1 payload, unchanged)       |
| Slot 1: ...                                                  |
| Slot 2: ...                                                  |
+--------------------------------------------------------------+
```

## Attach protocol (writer)

Store `gpu_luid`, `session_id`, `feeder_process_id`, `version`, `magic`, then set
`FEEDER_ATTACHED` in `flags` last (Release). Readers check `FEEDER_ATTACHED` first (Acquire).

## Write protocol

1. Pick slot `(latest + 1) % 3`.
2. Store `seq = odd` (Release).
3. Write the frame.
4. Store `seq = even, new` (Release).
5. Store `latest = slot` (Release).
6. Update `frame_number` and `heartbeat_ns`.

## Read protocol (never waits)

1. Load `latest` (Acquire).
2. Load `seq1` (Acquire); odd means `Torn`.
3. Copy the frame.
4. Acquire fence, load `seq2`; `seq1 != seq2` means `Torn`.
5. Validate magic, version and `FEEDER_ATTACHED`; dedupe by session as v1 does.

A writer killed mid-write leaves `seq` odd: that slot reads as `Torn` until a restarted
writer (new session) overwrites it.

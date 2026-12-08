**Status: built and gated; console timing owner-pending**

Head: `2ea66a48a074cb4a3664fa1a433b5214bafec141` (one commit, `Refs #5`).

### What changed

- `EDEN_SWAP_INDEX_BATCH` reads once, in `SwapStart` (the call that opens the store). It defaults to off.
- With the switch on, `PackPass` and `RecoverMemory` — the two calls that hold `pack_mutex` and append slots — open a `SwapIndexBatch`. Each `SwapAppend` in that call writes the slot bytes and keeps the hashes. One `pwrite` writes all those hashes to `index.bin` when the call releases `pack_mutex`.
- The on-disk format does not change: `store.bin` holds 64 KiB slots; `index.bin` holds one 8-byte hash per slot in slot order.
- `docs/GUEST-MEMORY-SWAP.md` lists the switch, its default `0`, and the crash rule.

### RED

Test seam: `eden_swap_check` (`src/guest_memory_service.inc`), run by `eden-memory-check` (`headless/memory_check.cpp`). New steps 68-74 cover the batched write, the read back with the switch off, and the per-slot write of the default.

The failing assertion is step 69: with `EDEN_SWAP_INDEX_BATCH=1`, two `SwapOutSlot` calls inside one `SwapIndexBatch` must add `index_writes == +1`. Before the change the switch is ignored and each slot writes its own hash, so the count is `+2` and the check reports `Swap store: step 69 failed`.

I could not capture that output. This Mac cannot build the host check: `make` and `cmake` are forbidden here, and no host binary exists. The CI gate does not build this check either, because `eden_swap_check` is under `#ifndef PS5_NATIVE` and the release build is PS5-native. So the RED and GREEN host-check results come from review, not from a run.

### GREEN

- `eglantineps5-ci-gate`: exit 0, `CI GATE PASSED 2ea66a48a074cb4a3664fa1a433b5214bafec141`, run 47951578764. The release build compiles the change.
- `python3 -B tools/test_check_swap_time.py`: 4 tests OK. These tests cover the log reader only, not the new switch.

### Acceptance criteria

1. Default off — yes.
2. One call that appends N slots makes one `index.bin` write — yes, for the call that holds `pack_mutex` (`PackPass`, `RecoverMemory`). A single `SwapAppend` already made one index write per appended slot before this change, so the batching unit is the lock-holding call, not `SwapAppend`.
3. Data write of a slot before the index write that names it — yes. The flush runs after every data write of the call.
4. Index write before the service marks those slots stored — **mismatch**. `SwapOutSlot` records a slot's unit numbers in memory as soon as its data write completes, before the call flushes `index.bin`. With AC2 (one index write per call) and in-session reads, AC4 cannot hold literally: the service must make a slot readable as soon as its data is on disk, and the index write can happen only at the end of the call. The implemented order is: all data writes, one index write, then release of `pack_mutex`.
5. Store written with the switch on reads back with it off — host check steps 70-72. Not executed here.
6. Format unchanged, so the b28-astc-wait build reads it — yes by construction: the same bytes at the same offsets.
7-8. OoT castle console timing — **owner-pending**. No console session ran. `EDEN_SWAP_TIME` reports the batched write in the existing `index_write_ms` and `index_writes`; `write_ms` stays the sum of the two stages. No existing log field was renamed, removed, or reordered.
9. Doc lists the switch, its default, and the crash rule — yes.

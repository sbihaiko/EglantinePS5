## Status: built behind `EDEN_SWAP_WRITER` (default off); CI gate green

Final head: `ce178ee07c0f1df58557e2e70e0392db2c350668` (one commit, carrying `Refs #11`).
CI gate: `CI GATE PASSED ce178ee07c0f1df58557e2e70e0392db2c350668 run 48431838712`
(release workflow on `gate/slot2`, https://github.com/sbihaiko/EglantinePS5/actions/runs/48431838712).

### What changed

- `src/swap_writer.h`: a header-only writer thread and a fixed queue of 4 jobs. A job carries the data write and the index write; the writer does the data write first, then the index write, and gives the block back only after both (AC 2). A failed write restores the slot on the console and stops the store, as a synchronous failure does.
- `src/guest_memory_service.inc`: `EDEN_SWAP_WRITER` is read once in `SwapStart` (default `0`). With it on, `SwapOutSlot` copies the units and hashes into writer-owned buffers, publishes the slot early, and returns without waiting for the storage. A reader of a slot the writer still holds (`SwapReadSlot`) waits for its data write. `RecoverMemory` (the urgent `wait` path) drains the writer before it returns what it freed. With the switch off, the append path is the code that was there before.
- The store's on-disk format is unchanged (AC 3): the data write always comes before the index write, so an index entry never names unwritten data; a crash can lose index entries only.
- Timers: `EDEN_SWAP_TIME` keeps every existing field in place and appends `queue_waits`, `queue_wait_ms`, `queue_wait_max_us` (AC 4 measurement). No field is renamed, removed or reordered.
- Host checks: `tools/check-swap-writer.cpp` (new; run by `tools/build-headless-host.sh`), and the swap store self-check in `headless/memory_check.cpp` grew from 74 to 82 steps (a writer-on session and a switch-off session).

### RED then GREEN

The host test first failed because the header did not exist:

```
tools/check-swap-writer.cpp:6:10: fatal error: 'swap_writer.h' file not found
    6 | #include "swap_writer.h"
      |          ^~~~~~~~~~~~~~~
1 error generated.
```

The behavioral RED (the same test against a writer that gives the block back right after the data write):

```
FAIL: order: the release comes after both writes
FAIL: order: the release comes after both writes
FAIL: index failure: no block goes back
swap writer: 3 check(s) failed
exit=1
```

GREEN after the fix:

```
swap writer PASS: the data write before the index write, the block after both
exit=0
```

The first gate run on this work also found a real host-build defect: the new `KeepForUnpack` call was not inside `#ifdef PS5_NATIVE`, so the host startup check failed to link (`undefined reference to Common::(anonymous namespace)::KeepForUnpack(long)`). The fix is in the same commit, and the gate passed on it.

### Open owner items (console sessions)

- The T1 timers precondition (IO, not CPU, as the main cost) is still unmeasured. No console session ran for this issue.
- AC 4 (the urgent-path wait falls with the switch on) needs two owner console sessions with `EDEN_SWAP_TIMERS=1`, one with `EDEN_SWAP_WRITER=1` and one with it at `0`, comparing `queue_wait_max_us` and the existing `pack_mutex` wait. I did not run such a session and do not claim one.

### Not run

`docs/adr/` and `scripts/checks/` do not exist in this tree, so `verify_adr_refs.py`, `verify_adr_citations.py` and `verify_adr_index.py` were not run. No ADR covers this area, so none was rewritten.

## FIX RUN: review findings addressed on `b98d767ca255`

### RED evidence (head `4549f689a`, before the fix)

The review's repro is malformed. On the reviewed head it exits 1:

```
$ ! grep -n 'Return the pending slot' src/guest_memory_service.inc && grep -n 'held = SwapHeld' headless/memory_check.cpp | grep -q .
exit=1
```

- The first half passes at every head. `git log -S 'Return the pending slot' -- src/guest_memory_service.inc`
  returns no commit, so the phrase never existed. A negated grep for a string that was never there
  proves nothing.
- The second half fails at every head. `git log -S 'held = SwapHeld' -- headless/memory_check.cpp`
  returns no commit. The check's steps live in `src/guest_memory_service.inc` (`eden_swap_check`);
  `headless/memory_check.cpp` only calls that function. The full repro cannot pass at any head,
  fixed or not.

Correct checks, run against `4549f689a` (each exits 1 = RED):

```
$ grep -q 'bool SwapHeld(std::uint8_t\* to, std::uint32_t slot)' src/guest_memory_service.inc; echo $?
1
$ ! grep -q 'return swap_check' src/guest_memory_service.inc; echo $?
1
$ grep -q 'if (data_batch && swap_data_kept) return 0;' src/guest_memory_service.inc; echo $?
1
$ grep -A1 'if (truncated) {' src/guest_memory_service.inc | grep -q 'swap_check_slots = 0;'; echo $?
1
```

At the final head all four exit 0.

### Answers to the findings

**1. BLOCKING, `SwapHeld` in `src/guest_memory_service.inc`.** Fixed with a caller-owned destination,
not with a documented dangling pointer. `SwapHeld` is now
`bool SwapHeld(std::uint8_t* to, std::uint32_t slot)`. It copies the slot into `to` on every path:
from `swap_batch_gather` under a `swap_batch_readers` count for a pending slot, and from the cached
run read from `store.bin` otherwise. No path returns `swap_check`. Callers updated:
`SwapFind` copies into its own 64 KiB buffer (it holds `pack_mutex`, so one writer); the host check
uses local buffers. `SwapReadSlot` never called `SwapHeld`: it reads with `SwapPendingRead` and
`SwapReadAt` into the caller's view, so it needed no change.

**2. DEBT, step 88 in `eden_swap_check`.** Step 86-88 now copies the pending slot into the caller's
`held_bytes` before `SwapWritePending()` and the further `SwapAppend`, and step 88 compares that
buffer. Step 89's reader thread keeps its own `copy` buffer, so the writer's next run cannot reach
it. Steps 85-89 checked against the new contract: 85 starts a session with the switch on; 86 appends
`run_a` and copies it out while pending; 87 flushes and appends `run_b`; 88 compares the caller copy;
89 does the same with a reader on another thread. No Linux CI job builds or runs `eden_swap_check`:
`release.yml` runs `tools/ci/build-release.sh` only, and the host tree that builds `eden-memory-check`
(`tools/build-headless-host.sh`, `make test`) is called by no workflow. Adding that second full host
build to every release run is out of scope for this fix, so no job runs it.

**3. DEBT, `SwapAppend` in `src/guest_memory_service.inc`.** The early return is now
`if (data_batch && swap_data_kept) return 0;`, so it applies to the batch path only and the non-batch
path keeps its earlier behaviour. `docs/GUEST-MEMORY-SWAP.md` now states both cases.

**4. DEBT, cached-run truncation.** The truncated return now sets `swap_check_slots = 0;` immediately
before `swap_check_last = 0xFFFFFFFFu;`. The pre-read `swap_check_slots = 0;` already covered the
reviewed head, so no stale window existed there; the explicit line keeps the invariant next to the
sentinel and satisfies the requested check.

Resolved items kept: the `swap_batch_readers` count in `SwapHeld`, `swap_data_slots_failed` with its
doc, and `static_assert(SwapUnits <= SwapBatchSlots, ...)`.

### Gate

Final head `b98d767ca2554d9b83ed627b6742df0bccd77e40`. The first two gate invocations were cancelled
by parallel squad slots on the same ref ("Canceling since a higher priority waiting request for
release-build-refs/heads/gate/slot1 exists"); they measured no build. The third dispatched on
`gate/slot2` and its last line is:

`CI GATE PASSED b98d767ca2554d9b83ed627b6742df0bccd77e40 run 48439215954`

### Host check

The host check `eden_swap_check` (`eden-memory-check`) did not run. This machine is a Mac and cannot
build the project. No console session ran: console sessions belong to the owner. Acceptance
criterion 5 (per-slot data write time with timers on) still needs the owner's console run with
`EDEN_SWAP_TIMERS=1`.

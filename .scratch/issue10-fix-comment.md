## FIX RUN: review findings addressed on `0452b1bcdd5a`

### RED evidence (from before the fix)

- The review's grep repro failed on the reviewed head `ce3ceb117d41`:
  `grep -n 'SwapHeld' src/guest_memory_service.inc | grep -q 'swap_batch_readers'` exited 1. It
  exits 0 now.
- `SwapHeld` returned `swap_batch_gather + ...` with no reader count held. Two new host-check steps
  (85-89 in `eden_swap_check`) exercise the defect: step 88 takes a held pointer, flushes the run,
  then lets the writer start a new run over the buffer; on the old code that pointer addressed the
  buffer and the `memcmp` saw the new run's bytes. Step 89 does the same with a reader thread while
  the writer starts the run. This machine is a Mac and cannot build; the host check runs under
  `make test` on Linux, and the release gate does not build it, so I did not run the old code to
  paste a failing step. The grep repro is the executable RED.

### Fix per finding

BLOCKING, `SwapHeld` pointer lifetime:

- `SwapHeld` copies a pending slot into `swap_check` while it holds a `swap_batch_readers` count
  (the `SwapPendingRead` pattern), then releases the count and returns the copy in `swap_check`.
  The returned pointer no longer addresses `swap_batch_gather`, so `SwapAppend`'s new run cannot
  write over it, and `SwapBatchBeginWrite` waits for the copy. `src/guest_memory_service.inc:848-901`.

DEBT:

- `SwapWritePending` counts a failed data write's slots in the new `swap_data_slots_failed`
  counter; `data_slots` now counts only the slots of a successful write. The new field
  `data_slots_failed` is appended at the end of `EDEN_SWAP_TIME`; no existing field was renamed,
  removed or reordered. `src/guest_memory_service.inc:628-639`, `:4283`, `:4297-4298`;
  `docs/GUEST-MEMORY-SWAP.md` updated.
- `SwapAppend` returns 0 once `swap_data_kept` is set, so no per-append write is tried again:
  `src/guest_memory_service.inc:998-1000`. A failed direct write also counts its slots in
  `swap_data_slots_failed`: `src/guest_memory_service.inc:1040-1041`.
- `SwapAppend` has `static_assert(SwapUnits <= SwapBatchSlots, ...)` at
  `src/guest_memory_service.inc:390-391`, and logs when an append does not fit what the buffer has
  left: `src/guest_memory_service.inc:1007-1016`.
- `SwapHeld` does not cache a span that the pending run cut short; it returns the copy without
  setting `swap_check_first`/`swap_check_last`: `src/guest_memory_service.inc:882-895`. A failed
  data write clears `swap_check_*`: `src/guest_memory_service.inc:631-635`.
- `headless/memory_check.cpp` (the host check `eden_swap_check`) gains steps 85-89: a held pointer
  survives the writer's next run, and a reader on another thread reads the slot while the writer
  starts a new run. The printed step count is now 89.

### CI wiring and ADR checks

`scripts/checks/` does not exist in this repository, so no ADR verifier ran; `docs/adr` was not
touched.

`eden_swap_check` is not wired into the release workflow. The gate builds only the PS5 release
(`make release` -> `tools/build-release.sh`). The host checks, `eden-memory-check` included, are
built and run by `tools/build-headless-host.sh` (`make test`), which configures and compiles a
separate full host Eden tree with clang-18 and Dynarmic. Adding it to
`.github/workflows/release.yml` would add that second build to every release run, so it is not
cheap and was left out.

### Gate

Final head `0452b1bcdd5a8ff177db60ac5e07c721d443082c`, release run 48429573515 on `gate/slot3`:

`CI GATE PASSED 0452b1bcdd5a8ff177db60ac5e07c721d443082c run 48429573515`

### Acceptance criteria

The acceptance criteria still match the change; no edit needed. Criterion 5 needs the owner's
console run with `EDEN_SWAP_TIMERS=1` to compare `data_write_ms / data_slots` against T2 alone. No
console session ran here.

## Status: review fixes are in

Head: `64a47fabdbfef5b84987089735c16debb58d2e48`
CI gate: passed on this head (run 47940273392).

### Blocking findings fixed
- `SwapAppend` with the switch on: a failed `store.bin` write now calls `SwapIndexBatchDrop()`. No index entry can name a slot whose data write failed.
- `SwapOff` now calls `SwapIndexBatchDrop()`. A pending batch never outlives its store, and a later `index.bin` never receives its hashes.
- `SwapAppend` with the switch on: an append that does not follow the batch's last slot flushes the batch first. The batch range stays one run, and no hash waits past a gap.
- `headless/memory_check.cpp` prints the true step count (84).

### Acceptance criteria
1. `EDEN_SWAP_INDEX_BATCH` defaults to `0` and is read once in `SwapStart`.
2. With the switch on, one call that appends N slots makes one `index.bin` write (harness step 78).
3. A slot's data write completes before the index write that names it (harness steps 71 and 74).
4. The index write completes before any of those slots enters the in-memory lookup (harness steps 72 and 80).
5. A store written with the switch on reads back with the switch off (harness steps 81-84).
6. The on-disk format of `store.bin` and `index.bin` does not change. A store written by this build reads back with the b28-astc-wait build, and the reverse.
7. `docs/GUEST-MEMORY-SWAP.md` lists the switch, its default (`0`), and the crash rule.

### Tests
The swap harness is `eden_swap_check` in `src/guest_memory_service.inc`, called from `headless/memory_check.cpp`. This machine is a Mac and cannot build the project, so I did not run the harness here. The CI gate built this head on Linux and passed `make release`. Harness steps 68-84 cover criteria 2-5.

### Waiting on the owner
The console criteria (index write time per slot, and `write_ms` per write, in an OoT castle session with the switch on against a session with it off) need the owner's console session. No console session ran. The per-stage timers from commit a5e30715 are kept so the owner can compare.

### Debt
`scripts/checks/` does not exist in the repository, so the ADR check scripts did not run. I did not change `docs/adr`. I did not add a host-level timing proxy: a wall-clock bound on `swap_index_write_ns` per slot would be flaky, and the timing intent stays with the owner's console comparison.

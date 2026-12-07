**Status: implemented, one commit at head `9a95e6f0` (full `9a95e6f06611d64373b368b85648ac43b294607f`), CI gate passed on it.**

### What changed

- `EDEN_SWAP_INDEX_BATCH` is read once in `SwapStart` and defaults to `0` (off).
- With the switch on, `SwapAppend` writes the slot bytes to `store.bin` first, then copies the hashes into a batch buffer. It does not insert the slots into the store's lookup table.
- A `SwapIndexBatchEnd` guard, declared after `pack_mutex` is taken in `ColdPass` and in `RecoverMemory`, calls `SwapIndexFlush` when the call returns, before the lock goes. That covers every early return too.
- `SwapIndexFlush` writes all the gathered hashes to `index.bin` in one `pwrite`, and only then inserts the slots into the lookup table.
- `SwapCheckReset` drops a pending batch, which is what a crash between the data writes and the index write does.

### Acceptance criteria (code)

1. The switch defaults to off and is read once, at startup: done in `SwapStart`.
2. One call that appends N slots makes one index write: the flush is called once per call that holds `pack_mutex`, so `swap_index_writes` grows by one.
3. The data write of a slot completes before the index write that names it: `SwapAppend` returns from the data `pwrite` before the hash joins the batch.
4. The index write completes before the store marks the slots as stored: here "stored in memory" is the store's lookup table (`swap_table`), which `SwapFind` consults. The insert happens only after the `index.bin` write returns success. The hashes in `swap_hashes[]` are filled at append time, so a fault handler that already points at a new slot verifies it from the data, which is on disk; that check is not a lookup hit.
5. A store written with the switch on reads back with the switch off: host check steps 81 to 84.
6. The format of `store.bin` and `index.bin` did not change, so the `b28-astc-wait` build reads the store back.
7. `docs/GUEST-MEMORY-SWAP.md` lists the switch, its default, and the crash rule.

### Test

- The RED test is in `eden_swap_check` (steps 68 to 84), with its summary in the `headless/memory_check.cpp` comment.
- The test was not run. The host check is built only by `make test` / `tools/build-headless-host.sh`, and this machine is a Mac, where the task rules forbid `make`, `cmake`, and `make test`. So this comment carries no test output.
- Expected RED before the change: step 70 fails, because `swap_index_writes` grows on every append, not once at the end of the call. Step 78 then fails too, because a second write follows the explicit flush.
- No console session ran. The console criteria wait for the owner: index write time per slot and `write_ms` per write in an OoT castle session, against a session with the switch off.

### Other notes

- The per-stage timers from a5e30715 are kept. No log field was renamed, removed, or reordered. With the switch on, `index_writes` counts one write per call instead of one per slot.
- `docs/adr` and `scripts/checks/` do not exist in this tree, so the ADR checks were not run.
- CI gate run 47936985706 passed for this commit.
- The issue is not closed.

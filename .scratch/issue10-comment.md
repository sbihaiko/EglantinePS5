## Status: implemented on `56cc21077431`

One commit: `swap: one data write carries the slots a call appends`.

### What changed

`EDEN_SWAP_DATA_BATCH` (default `0`, read once in `SwapStart`) makes a call that holds
`pack_mutex` gather the bytes of every store slot it appends into an 8 MiB buffer. When the call
lets the lock go, one `pwrite` writes them to `store.bin`. A fault handler that needs a slot the
call has not written yet reads it from the buffer, so a slot is readable from the moment its block
goes. When the buffer fills, its write goes out and the call gathers the next run in it.

### Acceptance criteria

1. Switch: `EDEN_SWAP_DATA_BATCH`, default off, read once in `SwapStart`. Done.
2. Slots side by side in one call go out in one data write. Done up to 8 MiB (128 store slots) per
   write. One nuance: a call that appends more than 8 MiB makes one write per run of up to 128
   slots, not one write for the whole call. This keeps the buffer bounded; each write still
   divides its fixed cost over up to 128 slots.
3. Data before index. `SwapAppend` defers the index entries while a data batch is open, even with
   `EDEN_SWAP_INDEX_BATCH=0`. Destruction order is data flush, then index flush.
4. On-disk format. `store.bin` is still 64 KiB slots appended in order and `index.bin` is still one
   hash per slot. The host check reads a batched store back in a new session with the switch off.
5. Per-slot data write time. `EDEN_SWAP_TIME` gains `data_slots` (store slots the data writes
   carried) as the last field; no existing field was renamed, removed or reordered.
   `data_write_ms / data_slots` is the per-slot cost, and `data_writes` shows the write count.
   `tools/check-swap-time.py` accepts the extra field.

### Tests

The host check `eden_swap_check` (`headless/memory_check.cpp`) has 10 new steps, 75-84: the switch
off is inert; with it on, two appends make no storage write before the batch ends, a pending unit
reads back from the buffer, the store then shows one data write carrying two slots and one index
write, and the store reads back with the switch off. The printed step count is now 84.

RED output: the steps run under `make test` on Linux (`tools/build-headless-host.sh`,
`eden-memory-check`). This machine is a Mac and cannot build, so I did not run them, and I have no
RED output to paste. The release gate does not build or run the host checks.

No console session ran here. Criterion 5 needs the owner's console run with `EDEN_SWAP_TIMERS=1`
to compare `data_write_ms / data_slots` against T2 alone.

### Gate

The gate dispatched release run 48423989183 for `56cc21077431` on `gate/slot1`, but a concurrent
squad child dispatched another release run on `gate/slot1` at 22:51:09Z. GitHub cancels the older
run on a ref, so run 48423989183 ended `completed cancelled` with no failed step. The gate exits 1
on that status, but no check measured a red on the code. The cancellation is an environment
collision, not a build or test finding.

Status: fix run for the review with verdict CHANGES. Final head `d59db25a0f86e0c3ae2b33af79ab8e80e3fe9e9e` (commit d59db25a "swap: the writer takes the appends in publish order").

Gate on the final head: `CI GATE PASSED d59db25a0f86e0c3ae2b33af79ab8e80e3fe9e9e run 48445917820` (exit 0).

## BLOCKING 1 — src/swap_writer.h:Run — fixed

- `Job` now carries `publish_seq` (src/swap_writer.h:47). `Publish` assigns it under the queue mutex (src/swap_writer.h:98).
- `Run` picks the state-1 job with the lowest `publish_seq` (src/swap_writer.h:171), so it writes the oldest queued append. `Run` writes one job fully (data, then index) before it takes the next one, so a later index write never starts before every earlier job's data write has finished.
- The two paths that write index.bin themselves with EDEN_SWAP_WRITER on now obey the same rule. The synchronous append in `SwapAppend` waits with `Writer::WaitBelow(first, 2000)` before its own index write (src/guest_memory_service.inc:995). `SwapIndexBatch::Finish` waits with `WaitBelow(swap_count, 2000)` (src/guest_memory_service.inc:920). A wait that finds a failed write, or times out, stops the store as a failed write does.
- Review repro: `grep -q 'publish_seq' src/swap_writer.h` exits 0 at the final head.

RED evidence at the host seam (tools/check-swap-writer.cpp, built with `c++ -std=c++20 -O1 -pthread -I src`), before the fix:

```
case: CheckPublishOrder
FAIL: publish order: the earlier append's data write comes first
FAIL: publish order: the later append's index write waits for the earlier append's data write
swap writer: 2 check(s) failed
```

After the fix: `swap writer PASS: the data write before the index write, the block after both`.

## DEBT 2 — src/swap_writer.h:WaitData — fixed

- `WaitData` reads `first`/`count` only for a published job. States 0 (free) and 5 (claimed, the caller is still filling the fields) are skipped (src/swap_writer.h:113-115). The fields are published by the state's release store in `Publish`; the reader's acquire load orders them. `WaitBelow` skips the same two states (src/swap_writer.h:135).

RED evidence (ThreadSanitizer probe against the base header):

```
WARNING: ThreadSanitizer: data race (pid=37506)
  Write of size 4 ... tsan-waitdata.cpp:17 (main thread)
  Previous read of size 4 ... EdenSwapWriter::Writer::WaitData(unsigned int, unsigned int) const swap_writer.h:103
SUMMARY: ThreadSanitizer: data race tsan-waitdata.cpp:17 in main
```

After the fix the same probe prints `tsan-waitdata done` and exits 0 with no warning.

## DEBT 3 — src/guest_memory_service.inc:RecoverMemory — fixed

- The drain for queued releases now runs before the keeper return as well (src/guest_memory_service.inc:4757). Every return that counts a queued release (the keeper's and the ordinary one) is preceded by it, so a call with `wait` true returns only after the writer gave the queued blocks back. A keeper call with `wait` false still does not wait, as its design says.
- `RecoverMemory` has no host-side seam: its body is `#ifdef PS5_NATIVE`, and the host branch returns 0. So no RED check could be written for this path.

## Other checks

- `docs/adr` does not exist in this tree, so no ADR needed a change. `scripts/checks` does not exist, so `verify_adr_refs.py`, `verify_adr_citations.py` and `verify_adr_index.py` could not run.
- The acceptance criteria of this issue still match the fix. AC 2 (release after both writes) and AC 3 (a crash during a queued write leaves the store readable) are the ones this change hardens. No AC text needs a change.
- The on-disk format of store.bin and index.bin is unchanged. No log field was renamed, removed or reordered.
- No console session ran. The only build check is the CI gate line above.

Refs #11

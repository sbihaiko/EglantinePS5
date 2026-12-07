## Fix run for the review (head 8cfdb0cf)

**RED evidence at 98a215d1** (what showed the defect before the fix):

- Finding 2: `grep -n PackWaiter src/guest_memory_service.inc` gave 3328, 4200 and 4210 as bare `PackWaiter waiter;`, and 4210 sat in the non-blocking spin (`for (unsigned tries = 0; !pack_lock.try_lock(); ...)`), so a caller that only tried the lock raised the shared count. It also cost one atomic RMW for each recovery attempt.
- Finding 3: `sed -n '4354,4356p'` gave `if (yielded) KeeperEnded(KeeperEnd::Waiter);` before the Target test, so a call that met its target after a yield was counted as `Waiter`.
- Finding 4: `grep -n end_waiter` gave one counter, raised by both the try_lock failure and the yield, so the acceptance measurement could not tell them apart.
- Finding 1: the keeper took `if (keeper)` first (line 4193) and returned or proceeded there; the `else if (wait)` (4198) and `else` (4204) branches, the only PackWaiter sites, are unreachable for the keeper. So at 98a215d1 the keeper already never constructed a PackWaiter. The class still had no guard, so nothing enforced that.

## Per-finding answers

1. **Blocking: refuted as stated; the invariant is now enforced.** The keeper's RecoverMemory call cannot reach a PackWaiter: the `if (keeper)` branch at line 4202 (head) returns on a failed try_lock and never falls into `else if (wait)` or `else`. The scanner and the keeper are separate threads (`std::thread(ScannerLoop)` 4038, `std::thread(ReserveKeeper)` 4040), so ColdPass never runs on the keeper thread either. In addition, `PackWaiter` now skips the count for the keeper: `explicit PackWaiter(bool keeper) ... raised(SwapKeeperYield() && !keeper)` (line 464), and all three sites pass the flag (3335, 4209, 4222). Proof commands, all exit 0:
   - `grep -q 'raised(SwapKeeperYield() && !keeper)' src/guest_memory_service.inc`
   - `! grep -q 'PackWaiter waiter;' src/guest_memory_service.inc`
   - `! sed -n '/^    if (keeper) {$/,/^    } else if (wait) {$/p' src/guest_memory_service.inc | grep -q PackWaiter`
2. **Debt: kept, with the reason written down.** The try path can spin for half a second for `pack_mutex`, and `pack_wait_max_us` reports that wait, so the keeper should cut it short as well. The raise is one atomic RMW for each RecoverMemory call, not for each try: PackWaiter is built once, outside the loop. Comment at 4218-4221; the docs row says so.
3. **Fixed.** Target is now tested first, Yield only otherwise (4367-4368), so `end_target` no longer undercounts a call that met its target.
4. **Fixed with a new field at the end only.** The `EDEN_SWAP_TIME` line now ends with `end_yield=` (3783, 3795). `end_waiter` keeps its meaning and includes yields, so the issue criterion "`end=waiter` count is above zero" still holds; `end_yield` isolates the yields so the measurement can tell them apart. No existing field was renamed, removed or reordered. The issue criteria still match; no edit to the issue was needed.
5. **No change; it already matches.** `SwapKeeperYield` reads its switch once with a function-local `static const`, as `SwapTimersOn` does (line 452 and line 431). `EDEN_SWAP_KEEPER` is read on each call on purpose for per-title defaults, with that reason in its comment (line 4446), so it differs by design.

## Gate and checks

- Final head: `8cfdb0cf40b0855552b876f1a0d1001e72debc59`
- Gate last line: `CI GATE PASSED 8cfdb0cf40b0855552b876f1a0d1001e72debc59 run 47944924531` (exit 0)
- `docs/adr` and `scripts/checks` do not exist in this tree, so `verify_adr_refs.py`, `verify_adr_citations.py` and `verify_adr_index.py` did not run.
- The console measurement (longest non-keeper `pack_mutex` wait below 50 ms, `end=waiter` above zero) still needs an owner session; I did not run one.

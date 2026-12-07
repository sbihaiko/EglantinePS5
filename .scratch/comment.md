## Status: code delivered at 98a215d

Commit `98a215d14333e778f6527531477cebc5ae048d44` carries the change in one commit ("Refs #6"). No log field was renamed, removed or reordered: `end=waiter` is a new source for the existing `end_waiter` field. The on-disk format of the swap store does not change. With the switch off, no thread changes the count and the keeper never reads it.

### What the commit does

1. `EDEN_SWAP_KEEPER_YIELD` is read once and defaults to off (`EnvOr("EDEN_SWAP_KEEPER_YIELD", 0)`).
2. `PackWaiter` raises `pack_waiters` before a thread asks for `pack_mutex`, and lowers it once the thread holds the lock. The scanner pass and both non-keeper request paths use it.
3. Between two slots, a keeper call reads `pack_waiters`. When it is above zero, the keeper stops before the next slot, skips the unit sweep, ends with `end=waiter`, and returns. The next tick asks for the same target.

### Acceptance criteria (code)

- [x] The switch defaults to off and is read once: `SwapKeeperYield()` in `src/guest_memory_service.inc`.
- [x] With the switch on, the keeper reads the count between two slots: the check sits before `PackSlot` in the slot loop.
- [x] Above zero, the keeper releases `pack_mutex` before it packs the next slot: the call breaks out and returns, and `pack_lock` unlocks on return.
- [x] The keeper records `end=waiter`: `KeeperEnded(KeeperEnd::Waiter)`.
- [x] The free target does not change: `bytes` and the keeper's `want` are untouched.
- [x] `docs/GUEST-MEMORY-SWAP.md` lists the switch, its default (`0`), and the widened `end_waiter` meaning.

### Console criteria: they wait for the owner

I did not run a console session and do not claim one. These two criteria are open:

- Longest non-keeper `pack_mutex` wait below 50 ms in an OoT castle session with timers on.
- `end=waiter` above zero in the same session.

One slot takes about 5 to 20 ms to pack in the baseline session, so 50 ms is roughly one to two slots.

### Tests

The only host harness for the swap code is `tools/test_check_swap_time.py` with `tools/check-swap-time.py`. It checks the `EDEN_SWAP_TIME` log format; it never reaches the keeper, whose code compiles only under `PS5_NATIVE`. So no RED test is possible on this Mac for this behavior, and I wrote none. I ran the harness on the final tree:

```
Ran 4 tests in 0.125s

OK
```

### Gate

`/Users/bihaiko/.local/bin/eglantineps5-ci-gate` on `98a215d`:

```
CI GATE PASSED 98a215d14333e778f6527531477cebc5ae048d44 run 47935992471
```

### ADR checks

`docs/adr` was not touched, and `scripts/checks/` does not exist in this repository, so the ADR checks did not apply.

The issue stays open for the owner's console session; I did not close it.

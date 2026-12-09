**Status: built and gated; the console measurement is open**

Head: `596572ac93a4bc62ff6b80c67ccbddf14d188994` (one commit, `Refs #8`).

### Switch

`EDEN_SWAP_HASH_RESOLVE` (default `0`), read once in `SwapStart` with the other store switches. With `1`, `SwapFind` resolves the unit's hash in the index in memory (`SwapResolve`) before it reads `store.bin`:

- a hash the index does not name: no compare read;
- a hash it names: one compare read at most (`SwapHeld` reads that slot, or a run of slots, in one call), and `memcmp` still decides.

With `0` the lookup keeps its old path, which reads each slot a hash names, up to eight.

`swap_compare_reads` is now kept whether or not `EDEN_SWAP_TIMERS` is on, so the host check can read it. The `EDEN_SWAP_TIME` line appends `resolve_hits` and `resolve_absent` after `hashes`; no existing field moved. The layouts of `store.bin` and `index.bin` do not change.

### RED

Test seam: `eden_swap_check` (`src/guest_memory_service.inc`), called by `eden-memory-check` (`headless/memory_check.cpp`). New steps 75 to 84 cover: no index entry costs no read; one entry costs one read and the bytes are compared; two slots that claim one hash cost one read with the switch on and two with it off.

The first failing step before this change is step 77: with `EDEN_SWAP_HASH_RESOLVE=1` a matched unit must cost exactly one compare read, but `swap_compare_reads` is kept only with the timers and stays `0`, so the harness prints `Swap store: step 77 failed`. Step 81 would follow: with the switch ignored the lookup reads the first slot, fails the compare, reads the second, and reuses it, where the step expects a miss after one read.

I could not capture that output. This Mac cannot build the project: `make`, `cmake` and `make test` were not run, there is no `.deps`, and the release gate builds PS5-native code only, which excludes `eden_swap_check` (`#ifndef PS5_NATIVE`). The RED and GREEN host-check results come from review, not from a run.

### GREEN

- `eglantineps5-ci-gate`: exit 0, `CI GATE PASSED 596572ac93a4bc62ff6b80c67ccbddf14d188994 run 48424369576`.
- `python3 -B tools/test_check_swap_time.py`: 4 tests OK (the log reader, unaffected).
- The first gate attempts were cancelled because other squad children force-push the shared `gate/slot1` ref. The passing run is on `gate/slot3`.

### Acceptance criteria

1. Switch on, default off: yes.
2. No index entry, no `store.bin` read: `SwapResolve` reads only the in-memory index; host check step 76.
3. Hash match, at most one read: host check steps 77 and 81.
4. Content equality still checked before reuse: `memcmp` in the switched path; host check step 81.
5. Compare-read count falls with the timers on: it falls only where the index names one hash for more than one slot (the host check shows 1 against 2). In a store where no two slots share a hash, every match costs its one read either way, so a console session may show the same count. The issue says to start only if the T1 timers show compare reads as a real share of the swap time, and no one measured that yet. **The console measurement is still open.**
6. On-disk format unchanged: `store.bin` and `index.bin` are untouched; the lookup reads `swap_hashes` as loaded at start.

### Debt

`scripts/checks/` does not exist here, so the ADR check scripts did not run. `docs/adr` was not touched.

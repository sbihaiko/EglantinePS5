Status after run-20261209-193527-64c8b2: the change is committed, and the release gate passed.

Head: `c31df2ae943f628bc32aeb0bb39df96a322837d2` (one commit on the run's branch, `Refs #18`).

## Switch

Name: `EDEN_CRAM_RECOVER_PIECES`. Default: off. Only `1` turns the behaviour on. Both the retry (`Eglantine/src/video_core/eden_recovery.cpp`) and the recovery (`src/guest_memory_service.inc`) read the switch once.

With the switch on, a recovery takes the whole ask, even when the pool already holds part of it in 2 MiB pieces. Packing that falls short goes on to the swap store. The retry asks for no less than the allocation's own size and stops after three tries. With the switch off, the reduction, the ending rules and the retry count stay as before.

## New log fields

The `EDEN_CRAM_PACK recover` line keeps `asked=`, `pool_free=`, `packed=`, `idle_blocks=`, `to_swap=`, `last_resort=`, `swap_written=` and `candidates=` with their names and their order. It now appends four fields:

- `ask_mib=`: the size the recovery was asked for;
- `run_before_mib=`: the pool's largest free run at the call's start;
- `run_after_mib=`: the pool's largest free run at the call's end;
- `wrote_mib=`: the MiB this call wrote to the swap store.

## RED evidence

`tools/check-recover-pieces.py` came before the code. It failed before the change with `src/guest_memory_service.inc does not read EDEN_CRAM_RECOVER_PIECES`. Its PC part could not compile either, because `src/guest_recovery_plan.h` did not exist. After the change it passes. It holds worked examples of both readings of the target. `make test` runs it through `tools/build-headless-host.sh`. This machine is a Mac: no make, cmake or make test ran here. I ran the check alone with `clang++`.

## Gate

Last line: `CI GATE PASSED c31df2ae943f628bc32aeb0bb39df96a322837d2 run 48424693718` (exit 0). The first dispatch, run 48423159542, was cancelled by a concurrent build on `gate/slot1` before it built anything; that is not a code defect. The re-dispatch built the same head and passed in 12m28s.

## ADR checks

`docs/adr` does not exist in this repository, and `scripts/checks` does not exist. I ran neither `verify_adr_refs.py` nor the other two, and I changed no ADR.

## The geometry question, both readings

(a) The 2 MiB pieces satisfy the allocation. `tools/patch-radv-pieces.py` prints its pieces line after a successful allocation, so no one contiguous run is required. The recovery returns the asked bytes in any pieces and pages guest memory to the store when packing falls short. This is the working default, and it is what the switch enables.

(b) The recovery must free one contiguous run as large as the ask. If a trace shows an allocation path with no pieces fallback, the contiguous run is what the allocation needs.

The panel ruling of 2026-12-09 is PROVISIONAL. The owner must ratify reading (a) or reading (b). The code keeps the old behaviour with the switch off, so either reading stays reversible.

## Acceptance criteria

The acceptance-criteria text now matches this decision: criteria 2 and 4 were updated in the panel ruling. I did not edit the issue. Criterion 4 (a console session through the first outdoor area) is still open: no console session ran here.

A full store, where the app may stop with the same report, is out of scope here, as the decision says.

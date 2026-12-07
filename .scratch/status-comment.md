Status: implemented on `e2d8ee4e491b0e0e81d9209ae6b3314a0efacdc9` ("texture_cache: skip a huge image that failed its allocation", `Refs #7`), one commit.

## RED first

`tools/check-huge-image-fail-fast.py` ran against a stub of `headless/huge_image_failures.h` before the unit existed:

```
Assertion failed: (IsHuge(8192, 4096, 1, 1)), function main, file <stdin>, line 17.
subprocess.CalledProcessError: Command '['/tmp/.../huge-image-fail-fast']' died with <Signals.SIGABRT: 6>.
```

Exit status 1.

## Green

- `headless/huge_image_failures.h` holds the host-free unit: `IsHuge` (32 Mi texels or more across all layers, depth counts as 1 when it is 0), the switch read once and off by default, the failed-record registry, and the `RetryAfterRecovery` counter.
- `tools/check-huge-image-fail-fast.py` checks AC 1, 3, 4, 6 and 7 against the header with no GPU. `tools/build-headless-native.sh` runs it in the release source checks, and the CI gate runs that build.
- `vulkan_memory_allocator.cpp`: with the switch on, a huge image does not call `RetryAfterRecovery` (AC 2).
- `texture_cache.h`: a failed huge image is recorded by guest address and shape. A later request with the same address and shape gets the no-image result without an allocation. The record clears when the pool's largest free block is larger than the recorded host allocation, so the next request tries once (AC 3, 4, 5). The rule uses the texel count alone (AC 6).
- The session log prints the skipped-request count and the `RetryAfterRecovery` call count every 600 frames and at the end of the session (AC 7, 8).
- `docs/OOT-MEMORY.md` has a section that records the switch and says the console session is pending with the owner, with no numbers (AC 12).

## Gate

Last line: `CI GATE PASSED e2d8ee4e491b0e0e81d9209ae6b3314a0efacdc9 run 47909895974`. Exit 0. Run: https://github.com/sbihaiko/EglantinePS5/actions/runs/47909895974

## Still open for the owner (AC 9-11)

Ocarina of Time castle entry console session:

1. The skipped huge-image request count is above zero.
2. The `RetryAfterRecovery` count is lower than with the switch off.
3. There is no missing geometry and no black screen.

No console session ran in this task.

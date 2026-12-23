# 265: Console build and the JIT far-code path

## Question

Does the console build use the far-code path that Lichii merge 5eea4401f7 (PR #3658) changes?

Answer: No. The console build sets `DYNARMIC_ENABLE_NO_EXECUTE_SUPPORT`. That flag compiles out `EnableFarCode`. Far code is off on the console JIT.

## Build flags and the file that sets them

The console build runs through `tools/build-headless-native.sh`.

1. `tools/build-headless-native.sh:48` starts the console CMake configure.
2. `tools/build-headless-native.sh:49` sets the toolchain `headless/ps5.cmake` and `-DPS5_NATIVE=ON`.
3. `tools/build-headless-native.sh:72` sets `-DDYNARMIC_ENABLE_NO_EXECUTE_SUPPORT=ON`.
4. `tools/build-headless-native.sh:72` sets `-DDYNARMIC_IGNORE_ASSERTS=OFF`.
5. `tools/build-headless-native.sh:64` sets `-DBUILD_TESTING=OFF` and `-DLICHII_TESTS=OFF`.

The toolchain include `headless/ps5.cmake` loads `tools/ps5.cmake`. That file sets `CMAKE_SYSTEM_NAME FreeBSD` (`tools/ps5.cmake:1`). It sets no dynarmic option.

The option is declared at `Eglantine/src/dynarmic/CMakeLists.txt:33`. Its default is `REQUIRE_WX`. Lines 28-32 turn `REQUIRE_WX` on only for OpenBSD, DragonFly, and NetBSD. The explicit `-D` value at line 72 overrides that default.

`Eglantine/src/dynarmic/src/dynarmic/CMakeLists.txt:406-407` passes the define to the `dynarmic` target as `DYNARMIC_ENABLE_NO_EXECUTE_SUPPORT=1`.

Other dynarmic options take their defaults on the console build. `DYNARMIC_ENABLE_CPU_FEATURE_DETECTION` is ON (`Eglantine/src/dynarmic/CMakeLists.txt:26`). `DYNARMIC_USE_LLVM` is OFF (`Eglantine/src/dynarmic/CMakeLists.txt:37`).

Host builds set the same flag. They do not build the console:

- `tools/build-headless-host.sh:50`
- `tools/linux/build-appimage.sh:19`
- `.github/workflows/release.yml:519` and `.github/workflows/release.yml:697`

`headless/CMakeLists.txt` does not set the flag.

## EnableFarCode state

Far code is off on the console build.

1. The define reaches the `dynarmic` target (`Eglantine/src/dynarmic/src/dynarmic/CMakeLists.txt:406-407`).
2. `BlockOfCode::EnableFarCode` runs its body only when the define is absent. The body sits inside `#ifndef DYNARMIC_ENABLE_NO_EXECUTE_SUPPORT` (`Eglantine/src/dynarmic/src/dynarmic/backend/x64/block_of_code.cpp:281-288`).
3. With the define set, `far_code_begin` stays `nullptr`. `HasFarCode()` returns false (`Eglantine/src/dynarmic/src/dynarmic/backend/x64/block_of_code.h:196`).
4. The emitter skips the far-code switch when `HasFarCode()` is false (`Eglantine/src/dynarmic/src/dynarmic/backend/x64/a64_emit_x64.cpp:242-250`).

The config request still reaches the emitter. `Eglantine/src/core/arm/dynarmic/arm_dynarmic_64.cpp:659` sets `config.far_code = true`. `Eglantine/src/dynarmic/src/dynarmic/backend/x64/a64_emit_x64.cpp:75-76` calls `EnableFarCode`. That call does nothing on the console build.

The PS5 port uses the x86-64 backend. `headless/fastmem_handler.cpp:19` includes `dynarmic/backend/x64/block_of_code.h`. The same fact appears in the comment at `tools/check-jit-protection.py:72`: "far code is off with W^X".

## Commit 5eea4401f7

The commit is missing from the local repository. `git cat-file -t 5eea4401f7` fails.

The issue names it as "PR #3658". That number does not match this repository. `a8fc994c0b` carries the subject "pr3655 gradientbordercardview fix (#3658)". The issue reference needs a check against the Lichii source.

The nearest local commit is `ebcd0ad119` ("dynarmic: cold code in a far region of the code cache"). It adds the far-code path. It changes nine files with 117 insertions and 10 deletions. The files include `block_of_code.cpp`, `block_of_code.h`, `a64_emit_x64.cpp`, `emit_x64_memory.cpp.inc`, and `config.h`.

This document does not state what 5eea4401f7 changes. The commit cannot be read here.

## Equivalent pressure path

The console A64 JIT has a cache-pressure path. It does not use far code. It performs a full clear.

1. `Eglantine/src/dynarmic/src/dynarmic/backend/x64/a64_interface.cpp:656` sets `MINIMUM_REMAINING_CODESIZE` to 1 MiB.
2. `a64_interface.cpp:672` checks `block_of_code.SpaceRemaining()` against that minimum.
3. `a64_interface.cpp:673-674` calls `EdenReportPressure()`, then `EdenClearGroup()`.
4. `a64_interface.cpp:863` defines `EdenClearGroup()`. It clears every member core. The loop at `a64_interface.cpp:903-904` calls `ClearCache` on each block and emitter.
5. `a64_interface.cpp:721-736` refuses precompilation while `SpaceRemaining()` is below half the code cache size.
6. `a64_interface.cpp:793` calls `EdenClearGroup()` from a second path.
7. `a64_interface.cpp:936-944` defines `EdenReportPressure()`. It prints `EDEN_JIT_PRESSURE` for the first 200 events per thread. It calls the weak hook `eden_jit_evacuation`. The hook is defined at `headless/performance.cpp:1552`.
8. The clear primitives are `block_of_code.cpp:257` (`BlockOfCode::ClearCache`), `emit_x64.cpp:446` (`EmitX64::ClearCache`), and `a64_emit_x64.cpp:271` (`A64EmitX64::ClearCache`).
9. Block invalidation runs through `emit_x64.cpp:453` (`InvalidateBasicBlocks`) and `a64_interface.cpp:799-801`.
10. Fastmem recompilation runs through `emit_x64_memory.cpp.inc:175-180`. It calls `InvalidateBasicBlocks` when the recompile flag is set. `emit_x64_memory.cpp.inc:202` calls `InvalidateCacheRange`.

The x64 backend in this repository writes only `block_lookups` to the shared counters (`a64_interface.cpp:589`, `a64_interface.cpp:628`). It does not write `cache_clears`, `blocks_compiled`, or `fastmem_recompiles`. Those fields exist in `Eglantine/src/dynarmic/src/dynarmic/interface/A64/config.h:222-228`. The arm64 backend writes them.

The 32-bit JIT is out of scope. Its pressure check at `a32_interface.cpp:200-205` was not traced to a clear.

## Recommendation

Drop the far-code port for the console build.

Reason for #261: the console build compiles out `EnableFarCode` (`block_of_code.cpp:281-288`). The far-code path does not run on the console JIT. A change that targets that path has no effect on console cache pressure.

Condition for the drop: the change in 5eea4401f7 must touch only the far-code path. The commit is missing locally. Confirm this against the Lichii source before closing #261. If 5eea4401f7 changes the clear or recompile path at `a64_interface.cpp:672-674`, this recommendation changes to a port.

## Counter to measure

Not applicable. The recommendation is drop.

## Open items

1. Fetch 5eea4401f7 from the Lichii source. Confirm its changed files.
2. Confirm the PR number. This repository does not match #3658 to that change.
3. The console JIT was not built or run. The 32-bit path was not traced.
4. `docs/adr` is absent from this repository. No ADR check applies.

FIX RUN: all four review findings addressed.

Head: `7e44c7c3899ba319c07a0f4fdbd857847d8701c3`
Host check: `tools/check-huge-image-fail-fast.py` exits 0.
Gate: `CI GATE PASSED 7e44c7c3899ba319c07a0f4fdbd857847d8701c3 run 47920509421` (release.yml, gate/slot2).

The review's two repro greps name `Eglantine/src/video_core/renderer_vulkan/vk_texture_cache.cpp`, but the clear/record/skip code lives in `Eglantine/src/video_core/texture_cache/texture_cache.h`. On the old head both greps miss the `.cpp` (exit 1). I ran the repros against the file that holds the code and against the extended check script.

RED on old head `e2d8ee4e` (source greps):

```text
== BLOCKING 1 ==
5569:                Eden::Performance::graphics_memory_free.load(std::memory_order_relaxed);
no graphics_memory_largest_block
== BLOCKING 2 ==
5559:    const GPUVAddr request_gpu_addr = gpu_addr;
5573:            .address = request_gpu_addr,
5729:                        .address = request_gpu_addr,
5746:                                static_cast<u32>(info.format), request_gpu_addr,
== DEBT 1 ==
Eglantine/src/video_core/renderer_vulkan/vk_texture_cache.cpp:3370: "Huge images (session): ..."
Eglantine/src/video_core/texture_cache/texture_cache.h:1590: "Huge images (session): ..."
== DEBT 2 ==
-rw-r--r--  headless/huge_image_failures.h
vk_texture_cache.cpp:2:#include "huge_image_failures.h"
vulkan_memory_allocator.cpp:37:#include "huge_image_failures.h"
texture_cache.h:64:#include "huge_image_failures.h"
```

RED on old head `e2d8ee4e` (extended `tools/check-huge-image-fail-fast.py`, exit 1):

```text
Huge image fail-fast: FAIL
 - Eglantine/src/video_core/huge_image_failures.h is missing (the header belongs under video_core)
 - headless/huge_image_failures.h still exists: renderer sources cannot include it
 - Eglantine/src/video_core/texture_cache/texture_cache.h does not include video_core/huge_image_failures.h
 - Eglantine/src/video_core/renderer_vulkan/vk_texture_cache.cpp does not include video_core/huge_image_failures.h
 - Eglantine/src/video_core/vulkan_common/vulkan_memory_allocator.cpp does not include video_core/huge_image_failures.h
 - a source still includes the header by its old unqualified name
 - the clear rule does not read the pool's largest free block hook
 - the clear rule still reads graphics_memory_free (that is not the largest free block)
 - the failure is not recorded at the address the overlap resolution resolved
 - the failure is not recorded with the shape the overlap resolution resolved
 - the failure is still recorded with the incoming request address and shape
 - the "Huge images (session)" line is printed from more than one path
 - the destructor still prints the session counts (a killed session loses them)
 - the session counts are not guarded by EDEN_HUGE_IMAGE_FAIL_FAST
```

GREEN on new head `7e44c7c3` (exit 0):

```text
Huge image fail-fast: PASS switch off by default, 32 Mi texel rule, shape match, code-covering clear and skipped count; allocator guard, resolved record/skip and one guarded session-count line checked
```

BLOCKING 1 — FIXED. The review is right. `graphics_memory_free` is the pool's largest block plus its free 2 MiB pieces, then less the guest headroom: `headless/performance.cpp:625-628` takes `std::max(largest, eden_pool_free_pieces())` and the hook is installed at `:679-681`; `src/guest_memory_service.inc:4287` defines the pieces counter. On a fragmented heap the pieces total can exceed every single block, so `ClearCovered` could drop a record no allocation can satisfy. Added `Eden::Performance::graphics_memory_largest_block` (`headless/performance.h:564-568`), installed by the PS5 build from the raw largest free region (`headless/performance.cpp:596-598`, `:632`, `:684-693`), and `ClearCovered` now reads it (`texture_cache.h:5643-5646`).

BLOCKING 2 — FIXED. The overlap resolution rewrites `gpu_addr` and `new_info.resources` (`texture_cache.h:5598-5630`). The skip check and the failure record now run after that resolution and use the resolved `gpu_addr` and `new_info` shape (`texture_cache.h:5633-5660` for the check, `:5723-5747` for the record). A request for the resolved address and shape is covered; a request that resolves to something else retries. The incoming `request_gpu_addr` variable is gone.

DEBT 1 — FIXED. The destructor no longer prints (`vk_texture_cache.cpp:3366-3368`); `TextureCache::TickFrame` is the one path, and its `frame_tick % 600` condition now also requires `Eden::HugeImageFailFast::Enabled()` (`texture_cache.h:1580-1584`). `grep -c 'Huge images (session)'` is 0 in `vk_texture_cache.cpp` and 1 in `texture_cache.h`. The TickFrame path prints when a count changes, so a session killed by the system keeps its last line. The line is new, so no existing log field was renamed, removed or reordered.

DEBT 2 — FIXED. Moved `headless/huge_image_failures.h` to `Eglantine/src/video_core/huge_image_failures.h` (git rename, 94% similarity). The three renderer sources now include `video_core/huge_image_failures.h`, an include root the release build already provides (`Eglantine/src/CMakeLists.txt:7`), so no headless include path is needed. `tools/check-huge-image-fail-fast.py` now also compiles the header from the core tree and checks the allocator guard (`vulkan_memory_allocator.cpp:480-486`), the resolved record/skip sites, and the one guarded session-count line. The allocator guard and record/skip checks pass on the new head and failed on the old one, as the RED output shows.

`docs/adr` does not exist in this repository, so there was no accepted ADR to rewrite, and `scripts/checks/` does not exist, so the three ADR verifiers were not run.

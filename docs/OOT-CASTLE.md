# Ocarina of Time: the end of a session at Hyrule Castle

Status 2026-12-07. Build `b28-astc-wait` (PR #137 head `87b94fcc` plus the ASTC transcode wait fix
`c508b01`). Console CFI-2014, firmware 11.200.005, docked, resolution 1x, output 1080p.

## The symptom

Entering Hyrule Castle ended the session in two ways.

- `std::bad_alloc` on the GPUBack thread (`crash-20261206-112500`). The crash report showed the
  largest free block of the pool at 2 MiB, the swap store at 7,418 of 8,192 MiB, and 3,015 slots
  refused by the write budget.
- `VK_ERROR_OUT_OF_DEVICE_MEMORY` later the same day. The largest free block was 1 MiB, the swap
  store was full (8,192 of 8,192 MiB), it had written 0 MiB that session, and 2,738 slots were
  refused by the store's size.

With the memory workarounds in place and the castle loading, the game ran at 29 to 31 FPS with
frames of 1 to 2.8 s each time the swap store took memory.

## What the community reports

- **Lichii #2172**: the kernel OOM-killer ends the app at Hyrule Castle on 16 GB handhelds. The
  conclusion was genuine memory pressure; a larger zram or swap file only delays it. No code fix.
- **Lichii #1179** and **#2515**: crashes entering the castle and the castle courtyard. Neither
  cause was established.
- **Eglantine #765**: a hang on the Castle Town loading screen. Still open; possible link to PR
  #909. Suggested tests: `EDEN_NX2_SPLIT=0` and `EDEN_NX2_NO_MESH=1`.
- **Eglantine #979** (merged): the ordered-read workaround of #976 cost Ocarina of Time about a
  fifth of its frame time, and the semaphore-mirror fix removes that cost. This gain belongs to
  the Eglantine-Community lineage. This port vendors `zortos293/Eglantine`, which has no ordered
  reads and therefore no such regression; the same gain is not expected here.

## What fixed it here

1. **Delete the swap store.** Remove
   `/data/eglantineps5/cache/swap/store.bin`, `index.bin` and `started`. The store is capped at
   8,192 MiB (4,096 slots of 2 MiB) whatever `EDEN_SWAP_MIB` says, and a full store refuses every
   write. The `started` file otherwise blocks the automatic start over for 24 h.
2. **Put the switches in the app folder's `env.txt`** (`/data/homebrew/PPSA98515/env.txt`). Every
   applied line appears in `stderr.log` as `EDEN_ENV NAME=VALUE`.
   - `EDEN_NX2_NO_MESH=1` is the fix for the castle. Driver memory fell from 4,308 to 660 MiB, the
     largest free block rose from 10 to 5,848 MiB, the swap wrote 0 bytes, and the frame rate went
     from 29 to 31 FPS with hitches to a steady 60 FPS. The picture was confirmed correct.
   - `EDEN_SWAP_BURST_MIB=4096` and `EDEN_SWAP_RATE_MIB_HOUR=32768` raise the write budget.
   - `EDEN_SWAP_MIB=12288` has no effect; the 4,096-slot cap wins.
3. **Never create `/data/eglantineps5/env.txt`** (the data directory, next to `config/`).
   `EarlyEnvironment`, a constructor that runs before libc start-up, reads it, and with the file
   present the app died at start every time: `SCE_SYSCORE_EVENT_APP_CRASH` within a second and no
   log written. Switches belong in the app folder's `env.txt` only.

## Measured frame rate

| Scene | Resolution | Result |
|---|---|---|
| Hyrule Field | 1x | 28 to 39 FPS, median about 29 |
| Hyrule Castle, before | 1x | 29 to 31 FPS, frames of 1 to 2.8 s |
| Hyrule Castle, with `EDEN_NX2_NO_MESH=1` | 1x | 60 FPS (the game's cap) |
| Hyrule Field, with `EDEN_NX2_NO_MESH=1` | 1x | unchanged |
| Hyrule Field | 0.75x | median about 40, about 38% more |

The 0.75x result shows the GPU limits the field scene. It also costs memory: a rescaled image keeps
the original and the scaled image (`docs/OOT-MEMORY.md`, finding 2). 1x was kept.

## The port to the current upstream core

Our port sits on upstream nx2 pin `babdb6bb` (imported as squashed commit `f188b0c4`); the port
delta inside `Eglantine/` is 405 files and 35,626 insertions (`f188b0c4` to `87b94fcc`).
Upstream head on 2026-12-06 is `be5ca0c9`, 1,036 commits later.

Branch `b29-core-update` replaces `Eglantine/` with `be5ca0c9` and re-applies the PS5 changes. The
merge had 156 conflicts; 43 peripheral files took our side, and 113 remain in
`Eglantine/src/{video_core,core,shader_recompiler,common}/` (597 hunks). Most of them are the
renderer passes, the memory manager and the shader cache, the parts our port changed the most.

The "+20% in Zelda" figure that circulated in December belongs to Eglantine-Community PR #979: the
ordered-read workaround of #976 cost about a fifth of Ocarina of Time's frame time, and the
semaphore-mirror fix removed it. That lineage is not this one. `zortos293/Eglantine` has no ordered
reads, so this port does not carry that regression and the port promises no frame rate gain. We
judge the port by what it must not lose: the 60 FPS at the castle, the shader cache warm at launch,
the water fix and the 2.0.0 intro fix.

The installed build, `b28-astc-wait` (`87b94fcc` plus `c508b01`), is the rollback. Reinstalling it
is one app install; the saves and the settings stay in `/data/eglantineps5`.

## The tests planned for the port

1. Build in CI with `.github/workflows/release.yml` and take the artifact.
2. Start a session and stay in Hyrule Field: expect 28 to 39 FPS, median about 29 at 1x over the
   same route, measured 10 minutes after launch. Parity is a median of at least 26.1 FPS (10% below
   29); below it is a reason to roll back.
3. Enter Hyrule Castle with `EDEN_NX2_NO_MESH=1` kept: expect no `std::bad_alloc` and no
   `VK_ERROR_OUT_OF_DEVICE_MEMORY`, 60 FPS, and a crash-free load.
4. Read the crash report and the swap store after the castle: expect 0 MiB written and the largest
   free block in the gigabytes. With live telemetry, watch driver memory through the session
   instead of waiting for a crash.
5. Check the picture against the installed build: bloom, flashes, water, the pause menu and the
   map. The renderer passes are where the merge took the most of our changes.
6. Play for about 30 minutes across field, castle and Kakariko: watch for texture pop-in and new
   shader stalls. The shader cache and the pipeline builder changed.
7. Check the clear-to-first-frame time with a cold cache (delete the shader cache, then launch) and
   with a warm cache: hitches of several seconds are a regression.
8. Play Ocarina of Time 2.0.0 (update v131072) past the intro: the play-report fix must still hold.
9. Start one other tested title (Mario Kart World or Donkey Kong Bananza) for ten minutes: the port
   must not bring back a crash the core fixed.
10. Check audio, controller rumble and a save and load round trip. Start and exit the app three
    times in a row.
11. Roll back to `b28-astc-wait` on any castle crash, any new visible artifact, a field median below
    26.1 FPS, a castle below 55 FPS without a crash, a hang elsewhere, a stall over 3 seconds
    after the cache is warm, or a save that does not come back.

## Where the settings live

- Settings JSON: `/data/eglantineps5/config/eglantineps5.json`. The FPS overlay is
  `video.fps_overlay`; the internal resolution is `video.resolution` (`0.5x` to `4x`).
- The console has no shell route to open this app. `launch PPSA98515` is refused with
  `0x80940004`, `hbldr .../eboot.bin` fails with "Malformed ELF file" (the eboot is a SELF), and
  `hbldr .../lapy.elf` turns the console off at once. Launch it from the home screen, or with
  `POST /api/titles/launch {"title_id":"PPSA98515"}` on ProsperoMgr's port 7070.

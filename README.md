<p align="center">
  <img src="sce_sys/icon0.png" width="128" alt="EglantinePS5 icon">
</p>

<h1 align="center">EglantinePS5</h1>

<p align="center">
  <strong>An unofficial Eden emulator port for PlayStation 5 homebrew</strong>
</p>

EglantinePS5 runs Switch and Switch 2 games on a PlayStation 5 with homebrew enabled. It is a port of [Eglantine](https://github.com/Djihads80/Eglantine), a Switch 2 capable fork of [Eden](https://github.com/eden-emulator/mirror). All credit for the emulator core belongs to the Eglantine and Eden projects and their contributors. EglantinePS5 is not affiliated with or endorsed by the Eglantine team, the Eden team or Sony.

This repository is the **sbihaiko fork** of EglantinePS5. It keeps the emulator core at the Eglantine `nx2` line and adds the PlayStation 5 work of this fork: the memory and swap work, the driver guard for broken pipelines, and the Ocarina of Time fixes. The running build is **v1.000.004**, a pre-release.

Video, audio, controller input, saves, mods, download sources and save sync work. Compatibility and frame rate vary between games.

## This fork

`main` holds the best build measured on a retail PS5 so far. A branch that ran in November 2026 holds the earlier Ocarina of Time line, and this fork keeps it as the tag `archive/main-2026-11-11`. Its open results and switches are not in this line yet; see [The current build](#the-current-build-14-december-2026).

The differences from the upstream EglantinePS5:

- **The swap store grows to 16 GiB.** The store used to stop at 8 GiB, whatever `EDEN_SWAP_MIB` said. It now takes the value of the switch, up to 16384. See [Memory and the swap store](#memory-and-the-swap-store).
- **A broken pipeline fails its build, not the app.** When a graphics pipeline has an active vertex stage and no vertex shader, the driver now fails that pipeline with `VK_ERROR_OUT_OF_DEVICE_MEMORY` and logs `EglantinePS5: graphics pipeline <hash>: vertex stage without a shader`. Before, the app continued with a pipeline that could not draw.
- **A pipeline is built again after the driver runs out of memory.** The build waits two seconds and keeps what it made.
- **The CI keeps the driver's build tree out of its cache**, so a cached driver always brings its Mesa tree.

### Features of this fork (15 December 2026)

These work only on this fork, and each switch is off unless `env.txt` sets it:

- **Per-game switch files.** Set `EDEN_ENV_GAME_FILE=1` and give a game its own switch values in `/data/eglantineps5/config/games/<TITLE_ID>.env`. The app applies the file over `env.txt` when that game starts, and restores the `env.txt` values when the game ends. The file has one `NAME=VALUE` line per switch, as `env.txt` does. A switch that the app reads once at start cannot change. See [docs/GAME-ENV-FILE.md](docs/GAME-ENV-FILE.md).
- **Home screen shortcut.** The **Home screen shortcut** row in a game's settings adds a tile to the PS5 home screen. The tile starts EglantinePS5 straight into that game; set the row to Off to remove the tile. See [docs/FORWARDER.md](docs/FORWARDER.md).
- **PS5 microphone input.** Games receive audio from the console's microphone input instead of silence. It is on by default; `EDEN_PS5_MIC=0` gives games silence.
- **Sources in the Downloads screen.** With `EDEN_SOURCE_EDITING=1`, **Settings > Downloads** adds, edits, removes, tests and orders sources, and writes `sources.json` for you.
- **Download queue controls.** Each of these is a separate switch in `env.txt`:
  - `EDEN_QUEUE_PICKED_FILES=1` queues only the picked files of a game, not all of them.
  - `EDEN_QUEUE_UPDATE_ALONE=1` queues an update of an installed game by itself.
  - `EDEN_QUEUE_DEFAULT_SOURCE=1` takes the first source with the game's title when an item has no source.
  - `EDEN_QUEUE_PAUSE_RESUME=1` pauses and resumes an item, and the Paused state survives a restart.
  - `EDEN_QUEUE_REORDER=1` moves a waiting item in the queue.
  - `EDEN_QUEUE_SOURCE_CHANGE=1` changes an item's source and restarts it from byte 0.
  - `EDEN_QUEUE_FINISHED=1` keeps the last 50 finished items in a Finished list.
  - `EDEN_QUEUE_SPACE_CHECK=1` checks free space before the queue takes an item.
  - `EDEN_QUEUE_SOURCE_REMOVED=1` marks the items of a removed source as Failed with "source removed".
- **Catalog sources.** With `EDEN_CATALOG_SOURCES=1`, the app reads `/data/eglantineps5/catalogs/<id>/manifest.json` and offers each valid catalog as a `catalog:<id>` source. `EDEN_CATALOG_LUA_ADAPTER=1` registers the lua adapter, and `EDEN_CATALOG_SMB_READ=1` offers `smb.list` and `smb.read` to a catalog. `EDEN_CATALOG_SMB_TRACE=1` logs each SMB call and its result to stderr. `EDEN_REMOTE_HASH_CHECK=1` checks each downloaded file against its source's hash (SHA-256 or CRC32). See [docs/SMB-SHARE.md](docs/SMB-SHARE.md) for the Samba share on the Mac and the example SMB catalog.
- **Game name and cover override.** `name_override` and `cover_override` in `eglantineps5.json` under `games/<TITLE_ID>` set a game's name and cover by hand. The library scan keeps them across scans. An empty field falls back to the ROM's own title and cover.
- **IGDB game facts on the loading screen.** With `EDEN_IGDB_FACTS=1` in `env.txt`, the loading screen shows the game's year, developer, publisher and platforms. It reads them from `<hash>.json` next to the game's cover `<hash>.tga` in `/data/eglantineps5/covers`. The console never asks IGDB and holds no IGDB credential. The fetch runs on the Mac: `tools/igdb-fetch.py` reads the Twitch client id and secret from the macOS Keychain (account `eglantineps5`, services `igdb-client-id` and `igdb-client-secret`), asks IGDB, and writes `<hash>.json` with the portrait cover, key art, logo and icon IGDB has. Run `python3 tools/igdb-fetch.py --console <ps5-ip> --out <folder> --upload <ps5-ip>` to read the library from the console and copy the files back over FTP (port 2121). A missing field is left out of the file. The switch is read once at start and is off by default.
- **Pin a game to the home screen.** The **Options** button in the library creates or removes the home screen shortcut tile for the selected game. The footer shows **Create shortcut** or **Remove shortcut**. Set `EDEN_HOME_SHORTCUT=1` and `EDEN_HOME_SHORTCUT_SWEEP=1` in `env.txt`.
- **PoorDS4 controller rediscovery.** When a DS4 controller joins after the payload starts, EglantinePS5 writes `/data/poords4/reset-game-pad-bridge`. PoorDS4 reloads its reader and finds the new controller. No `PoorDS4-stop.elf` / `PoorDS4.elf` restart is needed.
- **PoorDS4 bridge restart after an app close.** With `EDEN_POORDS4_AUTO_RESTART=1`, the next app launch sends `PoorDS4.elf` to the payload loader again when the supervisor record names an app-close stop (`lifecycle_reason=4`, `lifecycle_shutdown=1`). No manual `exec` of `PoorDS4.elf` is needed. The log shows `EDEN_POORDS4_RESTART action=<restart|keep>` for the decision and `EDEN_POORDS4_RESTART result=<ok|error>` for the send. A refused connection is retried up to 5 times, 500 ms apart; any other send failure sends once. Off by default.

## The current build (14 December 2026)

The current build is `main` at `3b8472b757`, CI gate run [49397636800](https://github.com/sbihaiko/EglantinePS5/actions/runs/49397636800). It is installed on a retail PS5 and passed a smoke test: Ocarina of Time started, ran 4 minutes with no crash file, and held 60 FPS on the title screen (322 to 323 frames in each 5.38 s window, `gpuback` 3.3 to 3.4 ms).

### Fixes landed on 13 and 14 December 2026

On by default:

- **Castle Town no longer freezes when device memory runs short** ([#121](https://github.com/sbihaiko/EglantinePS5/issues/121)). A draw whose device allocation fails is skipped and counted, and the frame goes on. Before, the session froze for about 50 s. The log shows one `EDEN_OOM_SKIP draws=<n>` line for each window with skips. `EDEN_DRAW_OOM_SKIP=0` brings the old behaviour back.
- **The ground no longer shows its normal map after the map screen closes** ([#127](https://github.com/sbihaiko/EglantinePS5/issues/127), [#129](https://github.com/sbihaiko/EglantinePS5/issues/129)). The staging buffer that holds an ASTC transcode source went back to the pool before the GPU copy that read it was done, and the next upload wrote over it. The buffer now stays busy until its copy ends. `EDEN_PS5_TRANSCODE_SOURCE_RETAIN=0` brings the old behaviour back. A test with `EDEN_NX2_ASTC_FUSED=1` confirmed the cause: the fault was gone, but the game became very slow.

Off unless `env.txt` sets them:

- **`EDEN_NX2_TC_KEEP_GPU_DEPTH=1`: shadows after the map screen closes** ([#120](https://github.com/sbihaiko/EglantinePS5/issues/120)). After the map closes, everything is in shadow. A trace with `EDEN_NX2_TC_TRACE=1` found the cause: the aggressive collector of the texture cache dropped the two shadow depth maps (4096×4096 and 12288×12288) with no guest copy, and the next frame made them again filled with zero. Zero depth puts every pixel in shadow. In that session the aggressive collector dropped 11,554 images and the bad-overlap collector 472. With the switch on, the collector keeps a GPU-written depth image that has no guest copy, but only the newest one at an overlapping range ([#197](https://github.com/sbihaiko/EglantinePS5/issues/197)). Older sizes that Ocarina of Time leaves at the same address are collected, so the driver memory does not grow across map cycles. The switch is off by default because it keeps more memory, and its cost in frame rate is not measured yet.
- **`EDEN_NX2_TC_GPU_DROP_WRITEBACK=1`** ([#120](https://github.com/sbihaiko/EglantinePS5/issues/120), first fix) writes back to guest memory a GPU-written image that the bad-overlap collector drops. It alone did not fix the shadows, because the aggressive collector drops most of these images.
- **`EDEN_SWAP_REUSE=1`: a store left full by an earlier session takes new pages again** ([#122](https://github.com/sbihaiko/EglantinePS5/issues/122)). A full store stayed full across sessions, so a recovery found no room and the app ended with `VK_ERROR_OUT_OF_DEVICE_MEMORY`. With the switch on, the slots of an earlier session that no page of this session holds count as free.

Ports of Lichii's performance series (SPEC 29, [#29](https://github.com/sbihaiko/EglantinePS5/issues/29)), each behind its own `EDEN_NX2_PORT_*` switch: the GPUBack split sync and the buffer-cache fast paths ([#37](https://github.com/sbihaiko/EglantinePS5/issues/37)), the render follower for Hyrule Field ([#38](https://github.com/sbihaiko/EglantinePS5/issues/38)), the vertex dirty-flag and read-race fixes ([#39](https://github.com/sbihaiko/EglantinePS5/issues/39)), the unlent, deferred-uniform and repack fixes ([#40](https://github.com/sbihaiko/EglantinePS5/issues/40)), and Lichii commits 53e049bf50, 05c43ff125, 0f13dd08c9 (video half) and 6e429eb4c3 (GPUBack half) ([#123](https://github.com/sbihaiko/EglantinePS5/issues/123) to [#126](https://github.com/sbihaiko/EglantinePS5/issues/126)).

Build: the CI now seeds the pinned zlib archive when its checksum fails during the driver setup. A failed download had turned a gate red with no fault in the change.

### Measured on 14 December 2026

Ocarina of Time on a retail PS5, with the play configuration below:

- **Castle Town runs at 15 to 18 FPS at first and about 29 FPS later.** The memory pool stays short, and the swap store writes up to 53 MiB at once.
- **The frame rate falls when many people are on the screen.** This is an observation in play; it is not measured yet ([#43](https://github.com/sbihaiko/EglantinePS5/issues/43), [#112](https://github.com/sbihaiko/EglantinePS5/issues/112)).
- **`EDEN_NX2_TC_TRACE=1` is for diagnosis only.** It wrote 128,000 lines in 8 minutes, and the game became very slow.

### The play configuration

The `env.txt` used to play on 14 December 2026 sets the swap and memory switches above (`EDEN_SWAP_MIB=16384`, `EDEN_SWAP_BURST_MIB=512`, `EDEN_SWAP_KEEPER=1`, `EDEN_PIPELINE_KEEP=3000`, and others), and turns on the ported Lichii work: `EDEN_NX2_PORT_PERF_COMMON`, `EDEN_NX2_PORT_RENDER_CORE`, `EDEN_NX2_PORT_PERF_CACHES`, `EDEN_NX2_PORT_PERF_GPU`, `EDEN_NX2_PORT_PAGE_TLB` and `EDEN_NX2_PORT_MEM_FAST`. The diagnostic switches (`EDEN_CPU_FRAME`, `EDEN_NX2_TC_TRACE`, `EDEN_PROFILE`) are off, and the two map switches of #120 are off.

### Findings of 14 December 2026

A review of the code that landed on 13 and 14 December, and a search of the forks for frame-rate work, gave these results.

- **The draw OOM skip of #121 leaves state behind** ([#130](https://github.com/sbihaiko/EglantinePS5/issues/130)). A skipped draw can leave buffers picked and the vertex buffers stale, and the unlent draw path is not covered.
- **`EDEN_NX2_PORT_STREAM_EXTEND_TICK` has no effect** ([#131](https://github.com/sbihaiko/EglantinePS5/issues/131)). Its production call is missing.
- **Smaller items** are in [#132](https://github.com/sbihaiko/EglantinePS5/issues/132).
- **The Hyrule Field series of Lichii (PR 3246 and 3259) is not ported yet** ([#38](https://github.com/sbihaiko/EglantinePS5/issues/38)). Lichii measured Ocarina of Time in Hyrule Field at 48.2 FPS before and 60 FPS after, on a PC.

Frame-rate work found in other forks, now open as ports:

| Change | Source | Claimed effect | Issue |
|---|---|---|---|
| `EDEN_NX2_SSBO_WRITES_SIZED`: a written storage binding takes its declared size | danueecitizen/EglantinePS5 `ef48c29aa9` | 30 ms to 21 ms a frame in Mario Kart World | [#134](https://github.com/sbihaiko/EglantinePS5/issues/134) |
| The render thread does not wait on its own read downloads | Lichii PR 3330 | removes a hang; no frame-rate claim | [#133](https://github.com/sbihaiko/EglantinePS5/issues/133) |
| `EDEN_UP_COND_BACK`: the back thread evaluates the conditional render macro | GrowingBlackBeans/PS5S2-source `7597362889` | the front drained in 16% of its samples in Ocarina of Time | [#135](https://github.com/sbihaiko/EglantinePS5/issues/135) |
| Fewer freezes on a cold pipeline cache | conongnang/Lichii `0a108b0b5a` | frames over 100 ms from 26 to 12 in Ocarina of Time | [#136](https://github.com/sbihaiko/EglantinePS5/issues/136) |

Other candidates, not open yet: Lichii PR 3408 and PR 3411 (fewer texture downloads), and Lichii `199eb1d242` (D24S8 readback packed on the GPU).

### Open work

- **Measure the frame rate in crowded places** ([#43](https://github.com/sbihaiko/EglantinePS5/issues/43), [#112](https://github.com/sbihaiko/EglantinePS5/issues/112)): Castle Town market against an empty place, with `EDEN_CPU_FRAME=1`, to find whether the CPU, the GPU or the GPU back half pays for the crowd.
- **Measure the cost of `EDEN_NX2_TC_KEEP_GPU_DEPTH=1`** before it can be on by default.

## Earlier changes (8 to 11 December 2026)

This build carries the memory work of v1.000.004 and nine more switches added on 9 December 2026. Each one sits behind a switch in the app's `env.txt` (`/data/homebrew/PPSA98515/env.txt`). All of them are off unless the file sets them, and with every switch off the app behaves as it did before.

The four swap switches:

- **`EDEN_SWAP_TIMERS=1`** logs the time of each swap stage: writing the data, writing the index, hashing and comparing pieces. In one session 225,725 hashes took 21.9 s; in another, 155,230 took 16.0 s.
- **`EDEN_SWAP_INDEX_BATCH=1`** writes `index.bin` once per swap call, not once per slot. In one session 515 data writes needed 17 index writes.
- **`EDEN_SWAP_KEEPER_YIELD=1`** keeps the keeper out of `pack_waiters` and splits the yield count, so one keeper call releases the pack lock between two slots.
- **`EDEN_HUGE_IMAGE_FAIL_FAST=1`** answers a huge-image request at once when memory cannot be given, instead of waiting for the recovery path.

Results of the sessions of 8 December 2026, with Ocarina of Time on a PS5 Pro:

- **Fixed: the app ended when the store filled.** A session ran 64 minutes. The store reached 8192 MiB of its 8192 and refused 1571 slots; the largest free block fell to 2 MiB, and the app stopped itself with `VK_ERROR_OUT_OF_DEVICE_MEMORY` on the GPUBack thread (`eboot+0xb7ee5`). That session had written 5532 MiB. `EDEN_SWAP_MIB=12288` had no effect: the store's slot count was fixed at 8 GiB, and the code took the smaller of the switch and that value. The store now holds up to 16 GiB, so the switch works up to 16384; its tables take 2 MiB more of the heap. The build after the fix logged `EDEN_SWAP on: ... may hold 12288MiB`, and the store passed 8 GiB in a later session with the app still running.
- **The frame rate of Ocarina of Time.** In a monitored session, 24 of 266 five-second windows fell below 20 FPS, most of them at area changes; the worst frames took 16.4 s (once), 4.6 s and 3.1 s. In the open field the game held 37 FPS with frames of 31 to 45 ms.
- **The pool was short most of the time.** In that monitored session, 128 of 317 memory reports had `short=1`. Hashing and comparing swap pieces took 121 s of CPU and 1.18 million hashes, and the store wrote 4868 times. The keeper was on, so it pages out before an allocation fails; the price is the stalls of 0.3 to 4.6 s.
- **Two pipelines fail in every session.** The driver guard rejected 20 builds of two pipelines (`537eb5f0f09111fb` and `48507a6e03d19fab`): the vertex stage is active and no vertex shader exists, compiled or cached. Eden never retried them, and no crash came from them. Issue [#16](https://github.com/sbihaiko/EglantinePS5/issues/16) tracks why the vertex shader is missing.

Settings of these sessions: the four switches above, `EDEN_SWAP_MIB=12288`, `EDEN_SWAP_BURST_MIB=4096`, `EDEN_SWAP_RATE_MIB_HOUR=32768`, `EDEN_SWAP_KEEPER=1`, `EDEN_NX2_ASTC_ARRAY_MIB=256`, `EDEN_NX2_DLSS_REPLACEMENT=native` and `EDEN_FASTMEM64=0`. `EDEN_NX2_NO_MESH` was not set.

### Switches added on 9 December 2026

These nine switches bound the memory a session keeps and the work a frame pays for. They came from a review of the code; none of them is measured enough to be on by default.

- **`EDEN_PIPELINE_KEEP=<n>`** sets how many built graphics pipelines a session keeps. Past `n`, the least recently used ones are evicted, and their SPIR-V stays for a cheap rebuild. A boot load builds about 3,600 of them, so a value near 3,000 evicts from the start. `EDEN_PIPELINE_PREBUILD=<n>` caps the pipelines a boot load admits to its background prebuild; `0` admits none and builds each at its first draw. `EDEN_PIPELINE_FAIL_MEMO=1` stops the retry loop of a pipeline whose build fails while the pool has 256 MiB free in one block ([#16](https://github.com/sbihaiko/EglantinePS5/issues/16)).
- **`EDEN_STAGING_KEEP_FRAMES=<n>`** gives the staging-buffer cap an age rule: buffers the last `n` frames used stay.
- **`EDEN_NX2_IDLE_FLUSH_US=<us>`** sets how long an idle GPU may wait before the deferred work is flushed. `EDEN_NX2_DMA_DEFER=1` leaves a DMA's command-list copies to the deferred flush.
- **`EDEN_PS5_PLACE`** now also places the `HostTiming` and `VSyncThread` threads by name. `EDEN_RADV_KICK_CPU=<cpu>` has the app place the driver's kick thread on one CPU.
- **`EDEN_JIT_NO_RUN_TIMER=1`** skips the run timers of the JIT, whose counters nothing reads. `EDEN_JIT_REENTRY_CACHE=<n>` keeps a core's own cache of re-entry lookups.

Results of the sessions of 9 December 2026, with Ocarina of Time on a PS5 Pro:

- **The pipeline bound works.** With `EDEN_PIPELINE_KEEP=3000` the boot load built 3,595 pipelines, and the cache then held at 3,000, evicting 5 to 59 at a time. Driver memory fell from 3,699 MiB in one session to 1,502 MiB in the next, and no evicted pipeline was translated again. The session held about 33 FPS at 15 minutes, where the session before it was at 15 FPS.
- **A full store at boot leaves no swap at all.** A session started with `store.bin` at 16,384 of 16,384 MiB, written by earlier sessions. It wrote 0 MiB and refused 9,166 pages, and the app stopped itself with `VK_ERROR_OUT_OF_DEVICE_MEMORY` after 30 minutes. Deleting `cache/swap/` with no game running gave the next session the whole store, and it then wrote 2,327 pages.
- **A smaller swap burst is much cheaper.** With `EDEN_SWAP_BURST_MIB=4096`, 2,327 writes took 250 s in all, about 107 ms each, and the frames stalled from 0.9 to 8.5 s around a burst; two frames took 11.9 s at 20 minutes. With `EDEN_SWAP_BURST_MIB=1024`, 2,027 writes took 18 s in all over 12 minutes, about 9 ms each. The store gave the memory back: the guest fell from 4,394 to 3,865 MiB, the driver held 1.5 to 3.3 GiB with the pipeline bound on, and the pool kept 200 to 600 MiB free.
- **The guest's memory still fills.** With every switch that was set, the guest still reached 3.9 to 4.4 GiB before the store took it back, and the pool fell to a few MiB. The switches delay the fall, and the store now gives memory back without ending the session; they do not remove the fall.

### Changes landed on 10 and 11 December 2026

These changes are on the branch `b29-core-update`. Three of them are on by default: the acquire drain change, the drain-stamp change and the start-up fix. Every other change sits behind a switch in `env.txt` and is off unless the file sets it.

On by default:

- **The app no longer aborts at start when `dev-settings.txt` exists** ([#47](https://github.com/sbihaiko/EglantinePS5/issues/47)). The first allocation of the process started the heap from inside the descriptor table's insert, and the heap's read of `/app0/dev-settings.txt` locked that table a second time. The app ended 0.2 s after launch, before it wrote a log. The heap now reads the file with the system's own calls, and the table skips a call that re-enters it.
- **Equal and mask acquires no longer drain the GPU threads** ([#35](https://github.com/sbihaiko/EglantinePS5/issues/35), a port of Lichii #3197). Ocarina of Time made 7,000 such acquires a second, 87% of its drains. `EDEN_NX2_ACQUIRE_ANY=0` brings the old behaviour back.
- **A waiting acquire's 1 ms drain valve now counts from the end of the drain and its fences** (SPEC 29, [#75](https://github.com/sbihaiko/EglantinePS5/issues/75), [#49](https://github.com/sbihaiko/EglantinePS5/issues/49)). `EDEN_NX2_DRAIN_STAMP_AFTER=0` keeps the old stamp, counted from the poll that drained.

Swap switches (SPEC 21 and the swap issues #8 to #11 and #23 to #33):

- **`EDEN_SWAP_HOT_COPY=1`** copies, at launch, the units the last session used into a new store pair. A failed copy leaves the old pair readable. The index records the last session that hit each unit.
- **`EDEN_SWAP_WRITER=1`** writes through an asynchronous writer thread. A slot's block goes back only after its data write and its index write.
- **`EDEN_SWAP_DATA_BATCH=1`** writes the data of several slots in one call.
- **`EDEN_SWAP_HASH_RESOLVE=1`** resolves a unit by its hash before it reads the store. **`EDEN_SWAP_SECOND_HASH=1`** keeps a second hash in memory for the slots verified this session, so they skip the compare read.
- **`EDEN_SWAP_VICTIM=1`** prefers a victim whose units already sit in the store. The pack lock now covers only the plan.
- **`EDEN_SWAP_UNIT_MAP=1`** keeps, for a slot that goes in 64 KiB units, where the store holds each unit and whether a guest wrote it. The pack rewrites only the units a write reached; the others go out from their place with no zstd, no hash, no compare read, and no data write.
- **`EDEN_SWAP_TIMERS=1`** now gives every slow frame six counters that name its cause, and the checker rejects a malformed or unreconciled stats line.
- **`EDEN_CRAM_RECOVER_PIECES=1`** takes a failed device allocation's whole ask in 2 MiB pieces, so no one run must cover it ([#18](https://github.com/sbihaiko/EglantinePS5/issues/18)). Off, a recovery takes only what the pool lacks, as before.

Video switches (SPEC 29, the port of Lichii's follower work, [#44](https://github.com/sbihaiko/EglantinePS5/issues/44) and [#45](https://github.com/sbihaiko/EglantinePS5/issues/45)):

- **`EDEN_NX2_PORT_PHASE9=1`** to **`EDEN_NX2_PORT_PHASE14=1`** turn on one phase each. They cover the unlent ring emplacement (9), the GPUBack hot paths (10), the unlent read downloads (11), the deferred render flush and the render image cache (12), the write-combined uniform stream and local write dedup (13), and the deeper follower ring (14). These phases are not measured on a console yet.

Tests: the core video tests now run in the release gate beside the build ([#42](https://github.com/sbihaiko/EglantinePS5/issues/42)), and gate builds no longer cancel each other ([#28](https://github.com/sbihaiko/EglantinePS5/issues/28)).

The changes of the earlier releases are in [docs/CHANGELOG.md](docs/CHANGELOG.md).

## Source code

The complete EglantinePS5 source is in this repository: the PS5 frontend and launcher in `headless/`, and the build and packaging tools in `tools/`. To build it yourself, run `make` on Linux (Ubuntu 26.04; WSL works). It fetches every dependency at its pinned revision and writes the release files to `dist/`; `make help` lists the other targets. See [docs/BUILDING.md](docs/BUILDING.md).

The emulator core lives in `Eglantine/`. It is part of this repository, and its changes are ordinary commits; see [Eglantine/UPSTREAM.md](Eglantine/UPSTREAM.md). The `tools/patch-*.py` scripts patch the RADV driver, not the core.

Local-wireless multiplayer through Eden rooms is experimental. See the [setup guide and current limitations](docs/MULTIPLAYER.md) and the [validation status](docs/MULTIPLAYER_IMPLEMENTATION.md). Tailscale forwarding is not yet qualified.

## Linux testing on a BC250

`make linux-appimage JOBS=4` builds a Linux Qt/SDL AppImage with separate debug symbols. `make linux-install` deploys it over SSH to `BC250_HOST` (default `bazzite@192.168.0.167`) using a separate test profile. See [Linux build and capture instructions](tools/linux/README.txt).

## Project foundation

> [!IMPORTANT]
> **Built on the [PS5 Native App Boilerplate](https://github.com/drakmor/ps5-native-app-boilerplate), the same native foundation used by ProsperoLight.**
> It provides the native PS5 application structure, runtime, packaging, and homebrew deployment foundation.

> [!IMPORTANT]
> **Graphics are powered by [ps5-opengl](https://github.com/darkxex/ps5-opengl).**
> This OpenGL implementation provides the native PS5 rendering layer used by the Eden graphics backend.

> [!IMPORTANT]
> **Vulkan is powered by Mihawk's [PS5 Mesa](https://github.com/mihawk-99/PS5_Mesa) and [PS5 Vulkan](https://github.com/mihawk-99/PS5_Vulkan).**
> Mihawk's Mesa/RADV driver for the PS5 runs EglantinePS5's Vulkan renderer. Many thanks to Mihawk for this work and for [all of the PS5 projects](https://github.com/mihawk-99) behind it.

> [!IMPORTANT]
> **Thanks to [ps5-vulkan](https://github.com/mpereiraesaa/ps5-vulkan) by mpereiraesaa**, an experimental Vulkan graphics and compute API for native PS5 homebrew.

## Features

- **Vulkan renderer (recommended)** - the default backend, running on Mihawk's PS5 Mesa (RADV) driver. OpenGL is also available; switch in **Settings > Video**.
- **Resolution and upscaling** - render at 0.5x to 4x of the game's resolution and choose Bilinear, AMD FSR, Bicubic, Nearest or AMD FSR 3.
- **Output resolution** - 1080p, 1440p or 2160p for the menu and the games.
- **120 Hz output** - a game can run on a 120 Hz output, which patches for more than 60 FPS need.
- **Frame generation** - one made-up picture between two of the game's, so 30 FPS looks like 60. See [Frame generation](#frame-generation).
- **Game files anywhere** - keys, firmware and games can live in any folder the PS5 can read.
- **Library, profiles and per-game settings** - covers, Continue Playing, up to eight profiles with their own saves and settings, and settings for each game.
- **Mods and cheats** - patches, replacement game files and cheats in a `mods` folder, each with its own switch.
- **Save data in and out** - import from a folder or a Ryujinx data folder, and export a copy.
- **Download sources and save sync** - games from a RomM server appear in the Library and download on demand; a profile can keep its save data on the server. See [Download sources](#download-sources) and [Save sync](#save-sync).
- **Controllers, audio and saves** - up to four DualSense controllers with rumble and motion, game audio, and save data. A controller type can be chosen for each game.
- **Typing text** - the PS5's own on-screen keyboard opens when a game asks for text.
- **Your language** - the launcher follows the PS5's language (29 languages; English otherwise).
- **Accessibility and themes** - larger text, high contrast, reduced motion, and a choice of themes and accent colors.
- **Performance switches** - seven switches that trade accuracy for speed, in **Settings > Performance**.
- **Shader cache** - shaders compiled in earlier sessions load when a game starts.
- **In-game shortcuts** - a performance overlay (Touchpad + R1), and Touchpad + L1 to end the game.
- **Updates from the menu** - when a newer release is listed on [prosperostore.net](https://prosperostore.net/app/PPSA98515/), EglantinePS5 offers it each time it opens.
- **Crash reports** - a report with that session's logs, kept in `/data/eglantineps5/logs`.

## Controllers from other pads (octet and PoorDS4)

EglantinePS5 reads the console's DualSense pads. Two companion payloads on
the same PS5 bring other controllers to it, and to every other app that reads
DualSense:

- **octet** (`sbihaiko/octet`, a fork of [sub0x00001/octet](https://github.com/sub0x00001/octet)): a USB
  controller becomes a virtual DualSense. It covers Atari, 8BitDo, Switch,
  Xbox and other USB pads, and binds each pad to a named PS5 user. The fork adds
  the controller maps and named-user binding of this console. See its
  [controller map](https://github.com/sbihaiko/octet/blob/main/docs/CONTROLLER-MAP.md).
- **PoorDS4** ([ItsBlurf/PoorDS4](https://github.com/ItsBlurf/PoorDS4)): a DualShock 4 stays a DS4,
  and PoorDS4 forwards its input to the running app (EglantinePS5, Eden or a
  PS5 game). EglantinePS5 asks it to rediscover a DS4 that joins later by
  writing `/data/poords4/reset-game-pad-bridge`.

Bluetooth pads from other platforms (Xbox, 8BitDo) come through **AnyPad**
(`sbihaiko/any-pad`, a fork of [elmonomalvad0/any-pad](https://github.com/elmonomalvad0/any-pad)).
[docs/CONTROLLERS.md](docs/CONTROLLERS.md) lists every controller of this
console, its path, its console user, and how to pair it and switch it off.

octet and PoorDS4 are separate payloads and are not part of EglantinePS5. Both
start from the console's autoload list. A USB pad through octet reaches
EglantinePS5 as an ordinary DualSense; a DS4 reaches it through PoorDS4.

## Install

> [!TIP]
> **Use [ShadowMountPlus 1.7beta4](https://github.com/drakmor/ShadowMountPlus/releases/tag/1.7beta4) or newer.** It mounts EglantinePS5 from the folder (or drive) you copy it to, and it also mounts `/data` and USB and extended storage drives into the app's sandbox. With an older ShadowMountPlus, EglantinePS5 falls back to its bundled [Lapy](https://github.com/mpereiraesaa/PS5-Lapy-JB-Daemon) helper (see [Elevation credits](#elevation-credits)).

1. Download and extract the release ZIP.
2. Copy the included `PPSA98515` folder to `/data/homebrew/PPSA98515` on the PS5 (or to another folder ShadowMountPlus scans, such as `/mnt/usb0/homebrew/PPSA98515`).
3. Make sure your jailbreak environment's local ELF loader listens on TCP port 9021. Updates from the menu use it, and with a ShadowMountPlus older than 1.7beta4 EglantinePS5 sends its bundled Lapy helper through it.
4. Put your own legally dumped keys, firmware and games in a **game files folder** (layout below). Keys and firmware are only needed for encrypted games (`.nsp`, `.xci`).
5. Launch **EglantinePS5**, open **Settings > Game files**, browse to that folder and select it. The default is `/data/eglantineps5`.
6. Close and reopen EglantinePS5, then open **Library**. Setup is checked when the app opens.

### Game files folder

Only these subfolders matter; the folder itself can have any name and location.

```text
<game files folder>/                    # e.g. /data/eglantineps5, /mnt/ext1/eden, /mnt/usb0/eden
├── keys/                               # only for .nsp and .xci games
│   ├── prod.keys
│   └── title.keys                      # optional
├── firmware/                           # only for .nsp and .xci games
│   └── *.nca                           # extracted firmware NCAs
├── roms/
│   ├── Game.nsp
│   ├── Game.xci
│   └── Game.nup                        # an unencrypted dump in one file
├── updates/                            # optional: update and DLC files
│   └── Game update.nsp
├── mods/                               # optional: mods, one folder per title ID
│   └── <title ID>/
│       ├── <mod name>/
│       │   ├── exefs/                  # code patches: *.pchtxt, *.ips
│       │   ├── romfs/                  # replacement game files
│       │   └── cheats/
│       │       └── <build ID>.txt      # cheats for one version of the game
│       └── cheat_<name>.txt            # optional: cheats without a mod folder
├── save-import/                        # optional: saves to import, one folder per title ID
├── ryujinx/                            # optional: a Ryujinx data folder to import saves from
├── save-export/                        # written by "Export a copy"
└── .remote-downloads/                  # downloads that are not finished yet
```

Extracted games can also be copied as `roms/<game>/exefs/main` with `romfs/` beside `exefs/`, or as `roms/<game>/base/exefs/main` with updates in `roms/<game>/updates/<decimal version>/`. A complete extracted dump kept entirely in `roms/<game>/updates/<decimal version>/` is supported too: when the base executable is absent, the Library finds the newest version containing `exefs/main`. None of these layouts needs keys or firmware. Use binary mode for FTP transfers.

An extracted dump can also be one `.nup` file in `roms/` ([NUP](https://github.com/a55uka/nup), made with its `nup pack`). It needs no keys. A file that is 4 MiB or more once unpacked is decoded once into `/data/eglantineps5/user/cache/nup/` and read from there afterwards. DLC packed into a `.nup` loads with the game.

The folder browser shows how many keys, firmware files and games each folder holds, so you can check a folder before selecting it. Moving your files later only needs a new selection in Settings.

### App data

EglantinePS5 keeps its own data in `/data/eglantineps5`, separately from the game files folder:

```text
/data/eglantineps5/
├── config/eglantineps5.json            # every profile's settings, and the game files folder
├── config/remote/                      # download sources and save sync
│   ├── sources.json                    #   the sources and how to reach them (written by you)
│   ├── queue.json                      #   the download queue
│   ├── <source>/catalog.json           #   each source's game list, kept for the next start
│   ├── save-sync.json                  #   where each profile syncs its save data
│   └── save-sync/                      #   what the save sync keeps
├── backup/save-sync/                   # save data the save sync replaced, the last three per game
├── backup/save-import/                 # save data an import replaced
├── cache/                              # RADV cache and the swap store
├── covers/                             # cached game covers, and <hash>.json IGDB game facts from tools/igdb-fetch.py
├── logs/                               # current and previous session logs, crash reports
├── previous-version/PPSA98515-backup/  # the version the last self-update replaced
└── user/                               # every profile's saves, and emulator user data
    ├── cache/                          # shader caches, and the NUP unpack cache
    └── lossless/Lossless.dll           # optional: your copy, for frame generation
```

The app itself stays in `/data/homebrew/PPSA98515`; its `env.txt` sits there too.

EglantinePS5 does not include keys, firmware, games, or other copyrighted console data. Dump these files from hardware and software you own. Do not download or redistribute them.

If EglantinePS5 cannot get access to the console's storage when it starts, the home screen says so and no game can be started. Your data is untouched; close EglantinePS5 and open it again. Keys, firmware and games that an early version kept in `/data/homebrew/PPSA98515/assets` are moved to `/data/eglantineps5` the first time this version starts.

### Updating

Close EglantinePS5 first. Your settings, saves, covers and logs stay in `/data/eglantineps5`, outside the app, so an update keeps them.

Once each time it opens, EglantinePS5 asks [prosperostore.net](https://prosperostore.net/app/PPSA98515/) which release of it is listed there. The request carries the app's title ID and nothing else. If the listed release is newer, a dialog offers it:

- **Update now** downloads the release ZIP, checks it against the SHA-256 in the catalog's signed list, and unpacks it beside the app. Then the update helper (`self-updater.elf`, sent to the payload loader on port 9021) replaces the app's files. Open EglantinePS5 again to use the new version.
- **What's new** shows the release notes. **Skip** keeps the version you have; the dialog shows again at the next start.

Without a network, nothing is shown. When EglantinePS5 cannot install the release itself, or the menu has just come back from a game, it says **Update available** at the top right for ten seconds instead, and a folder install still works: copy the `PPSA98515` folder from the new release ZIP over `/data/homebrew/PPSA98515`, replacing the files it has, then start EglantinePS5. Keep `self-updater.elf` in the app folder; an update from the menu sends it to the payload loader.

### Going back to the previous version

When EglantinePS5 updates itself, the files of the replaced version stay in `/data/eglantineps5/previous-version/PPSA98515-backup`, until the next update replaces them.

1. Close EglantinePS5.
2. Copy everything inside that folder over `/data/homebrew/PPSA98515`, replacing the files it has, for example over FTP.
3. Start EglantinePS5. The About screen shows the version that is running.

The update is offered again at the next start; choose **Skip** to stay. Settings, saves and game files are not part of this. An update done by hand keeps no previous version.

### Moving save data

Emulators like Eden keep a save as the files the game wrote, so nothing is converted: folders are copied. In the Library, press Triangle on a game and pick **Save data**.

- **Import from a folder.** Copy the game's save folder into `save-import/<title ID>/`. The title ID is the 16-character code in the game's file name.
- **Import from Ryujinx.** Copy Ryujinx's data folder (the one that holds `bis/`) to `ryujinx/`. EglantinePS5 finds the game's save in it.
- **Export.** Square writes `save-export/<title ID>-<date>-<time>/`, with `account/` and `device/` inside. An exported folder can be imported again.

Cross imports, and asks before it replaces a save. The replaced save moves first to `/data/eglantineps5/backup/save-import`.

### Mods

A mod changes a game: a code patch (`.pchtxt` or `.ips` files in an `exefs` folder), replacement game files (a `romfs` folder), or cheats (a `cheats` folder).

- **Add a mod.** Copy it to `mods/<title ID>/<mod name>/`, next to `roms/`. The Mods screen names the exact folder, and Square creates it.
- **Add cheats.** Put the file at `mods/<title ID>/<mod name>/cheats/<build ID>.txt`, or straight into the title's folder as `mods/<title ID>/cheat_<name>.txt`. A cheats file can hold many cheats; when a mod lists more than one, the Mods screen shows each with its own switch, and cheats that replace each other take each other's place.
- **Switch it on or off.** In the Library, press Triangle on the game and pick **Mods**. A change applies the next time the game starts.
- **Match the game's version.** A patch made for another version of a game is ignored without a message, so check that the mod matches the update in `updates/`.
- **Frame rate patches.** A 60 FPS patch works on the 60 Hz output. A patch for more than 60 FPS needs **Refresh rate** at 120 Hz in the game's settings and a display that shows it.

EglantinePS5 does not include or download mods.

## Download sources

A download source is a server in your network that has games, such as a [RomM](https://github.com/rommapp/romm) server. Its games show up in the Library without taking space on the console, and a game is downloaded to the game files folder when you want it. Nothing is streamed. **Downloads need an FTP server running on the console** (port 2121): it writes the downloaded files.

With `EDEN_SOURCE_EDITING=1` in `env.txt`, **Settings > Downloads** adds, edits, removes, tests and orders sources. To write the file instead, save `/data/eglantineps5/config/remote/sources.json` on the console and open **Settings > Downloads**:

```json
{ "sources": [
    { "type": "romm", "name": "Home", "url": "http://192.168.1.20:3000", "token": "rmm_..." }
] }
```

- **The Library.** A game that is not on the console has a darker cover with a cloud. Its row names its source, or says **Queued**, how far its download is, or **Download failed**.
- **Play.** Cross downloads the game first and starts it when all of it is there. Circle lets it download in the background; Square cancels it.
- **Download ahead.** Square puts a game in the download queue and takes it out again. The queue downloads one game at a time while the menu is open, also after a restart.
- **Where the files go.** The game goes to `roms/` under its name on the source; its updates and DLC go to `updates/`. Only `.nsp`, `.xci` and `.nup` files are downloaded.
- **Interrupted downloads.** A download is written to `.remote-downloads/` and moved to `roms/` only when all of its files are complete. It goes on from where it stopped, and the last 4 MB are downloaded again.
- **Checked as it comes.** Each NCA of an NSP or XCI is checked against the SHA-256 it is named after, with no keys needed. A damaged file is deleted and the download fails saying so.
- **Making room.** Triangle in the Library, then **Delete from console**, deletes a downloaded game and its updates and DLC. Its save data, settings and mods stay.

Sign-ins live in `sources.json` as plain text, and whoever can reach the console's FTP server can read the file: give a source a token made for it, with only the scopes it needs. Download sources need filesystem access (the payload loader on port 9021) and an FTP server on the console.

### RomM

`"type": "romm"` is a [RomM](https://github.com/rommapp/romm) server. Its entry has the server's `"url"` and a `"token"`: in RomM, create a client API token (your profile, **Client API tokens**) with the scopes `platforms.read` and `roms.read`. `"username"` and `"password"` work instead of `"token"`, and `"platform"` names the platform's slug when the server does not call it `switch`. In RomM a game is a folder, with its updates in `update/` and its DLC in `dlc/`.

### Quick start with RomM

1. **Put the games on the server** under `roms/switch/`: a game as one `.nsp` or `.xci` file, or as a folder with the game's file, its updates in `update/` and its DLC in `dlc/`. Start a scan in RomM.
2. **One RomM user per person.**
3. **Downloads.** Create a client API token with the scopes `platforms.read` and `roms.read`, write `sources.json` with the server's address and that token, start an FTP server on the console on port 2121, and open **Settings > Downloads**.
4. **Save sync.** Open **Settings > Save sync**, Cross on a profile and choose the server. Scan the QR code with your phone, sign in to RomM as that profile's user and approve the code.

## Save sync

Each profile can keep its save data on a server, such as a [RomM](https://github.com/rommapp/romm) server (5.0.0 or newer), the way Steam keeps it in the cloud: before a game starts, its save data is put in step with the server's, and after the game ended the new save data goes to the server.

- **Pair a profile, without typing.** **Settings > Save sync**, Cross on a profile, then scan the QR code and approve it on the server. The code lasts ten minutes. Square, pressed twice, unlinks a profile; its save data stays on the console and on the server.
- **Or set it up over FTP.** Fill in the profile's entry in `/data/eglantineps5/config/remote/save-sync.json` with the server's `"type"`, `"url"` and sign-in.
- **One server user for each person.** Each profile gets its own user's sign-in, so two people's save data stay two.
- **Before a game.** Starting a game opens a dialog while its save data is synced. When the server's save data is newer, it replaces the console's. When the server cannot be reached: **Play anyway**, **Try again** or **Back**.
- **After a game.** Once the menu is back, the game's save data goes to the server, and a notice at the top right says so. A failed sync is tried again each time the menu opens.
- **Changed on both sides.** A dialog asks which one stays: **Keep this console's**, **Take the server's** or **Change nothing**.
- **Nothing is lost.** Save data replaced on the console moves first to `/data/eglantineps5/backup/save-sync/<profile>/<title ID>/<time>/`; the last three of each game are kept.

A game's save data is its folder `user/nand/user/save/0000000000000000/<profile ID>/<title ID>/`, packed as one zip the way Argosy packs Eden's save data. Save data a game keeps for the whole console is not synced.

### RomM

With an older RomM than 5.0.0 nothing is synced, and every sync says so with the server's version. Paired from Settings > Save sync, RomM's device authorization does the signing in. Set up over FTP instead, the entry has the server's `"url"` and a `"token"` of the profile's own user, with the scopes `platforms.read`, `roms.read`, `assets.read`, `assets.write`, `devices.read` and `devices.write`. The console is registered once as a device of that user, **EglantinePS5 (PS5)**. A game's save data is in its slot `autosave`, for the emulator `eden`, as Argosy keeps Eden's.

## Settings

### Performance settings

**Settings > Performance** trades accuracy for speed, for every game. A change applies when a game starts.

| Setting | In the file | Default | What it does |
|---|---|---|---|
| Compile ahead | `block_list` | off | The code a 64-bit game compiled in earlier sessions is compiled again on a spare CPU as it starts, so the game stutters less when it reaches that code. In the one large game it was measured in, the game loaded sooner and its first seconds of play held their frame rate, while the emulated processor worked about a tenth harder afterwards. It has run in one game on the console so far; switch it off if a game misbehaves. |
| Asynchronous shaders | `async_shaders` | on | A new effect is drawn once its shader is ready instead of pausing the game for it. Things can be missing for a moment. |
| Faster GPU emulation | `fast_gpu` | off | The emulator's lowest GPU accuracy. Faster in demanding games; graphics can be wrong. |
| Faster CPU emulation | `unsafe_cpu` | off | Less exact floating-point math. A few games misbehave. |
| Faster DMA | `unsafe_dma` | off | Less exact memory transfers to the GPU. A few games show wrong graphics. |
| Reactive flushing | `reactive_flushing` | on | Keeps what a game reads back from the GPU exact. Off is faster; some effects break. |
| Skip CPU invalidation | `skip_invalidation` | off | Skips some checks when a game changes memory the GPU uses. Textures can be stale. |
| Swap file | `swap_file` | on | A game short of memory may write some of it to the console's storage: at most 1 GiB at once and 8 GiB an hour, and flash storage wears with every write. Off, nothing of a game is written there, and a game that runs out of memory ends instead (Mario Kart World after about 10 minutes on a PS5 Pro). See [Memory and the swap store](#memory-and-the-swap-store). |

The **Swap file** row and its per-game switch belong to the #3166 port (ticket #55). They appear only with `EDEN_NX2_PORT_PERF_COMMON=1` in `env.txt`; the switch is off by default. With the switch off, the base rule applies: `"swap_file": false` under `"performance"` in the settings file switches the store off for every game.

A Switch 2 game (title IDs that start with `0400`) starts from the emulator core's own defaults: **Faster GPU emulation** on and **Reactive flushing** off. Without them the core's second GPU thread stays off and every GPU fence waits for the console's GPU; Mario Kart World's title screen ran at about 11 FPS with the general defaults and about 24 FPS with these (see [docs/MKW-TITLE-FPS.md](docs/MKW-TITLE-FPS.md)). The game's own values still win.

The Legend of Zelda: Ocarina of Time starts with **Faster CPU emulation** on, which gains about 2.5 to 3% more frames.

A game can have its own values: in its settings, **Performance**. In the settings file, `"performance"` at the top level is what the switches set, and one inside a game's entry under `"games"` is that game's, whose values go first.

```json
{
  "performance": { "block_list": false, "async_shaders": true, "fast_gpu": false, "unsafe_cpu": false,
                   "unsafe_dma": false, "reactive_flushing": true, "skip_invalidation": false,
                   "swap_file": true },
  "games": { "0100000000010000": { "performance": { "fast_gpu": true } } }
}
```

One more value has no switch in the launcher: `"gpu_clock"`, which is `"normal"`, `"boost"`, `"overclock"` or `"fixed"`. It sets how fast the GPU looks to a game: with boost (the default) the GPU's time for a frame looks 4 times shorter, with overclock 16 times, with fixed 256 times. A game that picks its render resolution from that time keeps the highest one for longer the faster the GPU looks. Mario Kart World gets fixed unless the file says otherwise: with boost a single late frame made it change its resolution every frame, and graphics memory grew from 4.5 GB to 6-7 GB until the session ended (see [docs/GUEST-MEMORY-SWAP.md](docs/GUEST-MEMORY-SWAP.md)).

### Memory and the swap store

A game's memory, its graphics memory and the emulator's own share one pool (about 13.4 GB on a PS5 Pro, 12.2 GB on a PS5). When a game fills it, EglantinePS5 first compresses memory of the game that nothing has touched for a while, in pieces of 64 KiB (a touch brings one piece back). Memory that does not compress, mostly texture and sound data the game keeps after the GPU has its copy, can go to a swap store on the console's storage instead, and is read back when the game touches it.

The store is the one [PS5_Lichii](https://codeberg.org/mihawk/PS5_Lichii) uses: `store.bin` and `index.bin` in `/data/eglantineps5/cache/swap/`. It is kept between sessions and found by its contents, so memory whose bytes the store already holds goes there without a write. It is written to as little as possible, because the storage's flash wears with writes:

- Nothing is written unless an allocation has already failed and asked for memory back, and then only what the pool lacks and the store does not hold yet. A game that fits writes nothing.
- Only memory nothing has read or written for a while goes to the store. Memory the game keeps reusing goes last.
- A slot of the store is never written twice. The store grows up to `EDEN_SWAP_MIB` (16 GiB at most) and never into the last 1 GiB the storage has free. With less than a quarter of its size left it starts over at the next launch, once a day at most.
- At most 1 GiB at once and 8 GiB an hour. With the budget used up, or the store full, nothing more is written and the game runs as it does without the store.
- Everything read back is checked against a hash taken when it went.

On a PS5 Pro, Mario Kart World wrote 0.5 to 0.9 GiB in a 30-minute session (without the store its session ends after 10 minutes); The Legend of Zelda: Ocarina of Time and Donkey Kong Bananza wrote nothing. Before memory went in 64 KiB pieces the same 30 minutes wrote 2.2 to 2.5 GiB and an hour about 7 GiB, so that a store of 8 GiB was little more than an hour of Mario Kart World; at the 16 GiB bound it is about two hours, and an hour has not been measured since. Once the store is full, long sessions end early again until it starts over at a launch the next day.

Deleting `cache/swap/` while no game runs is always safe. It is only worth doing when the store has stopped taking pages: a store that already holds the memory a game needs saves the writes, while an empty one makes the game write all of it again. Measured with Ocarina of Time on 9 December 2026:

| Store at the start of the session | Session | Writes | Write time | Windows below 20 FPS | Worst frame |
|---|---|---|---|---|---|
| Empty | 5 minutes | 1,728 | 72 s | 16 of 43 (37%) | 18.5 s |
| Kept from the session before | 12 minutes | 2,027 | 18 s | 8 of 133 (6%) | 3.1 s |

The kept session averaged 37.7 FPS.

With `EDEN_NX2_PORT_PERF_COMMON=1`, **Swap file** in **Settings > Performance** switches the store on or off for every game, and a game's own settings (**Performance**, **Swap file**) for that game. A global `"swap_file": false` under `"performance"` still wins over a game's own `true`: the two are combined with AND. A game with it off writes nothing to the storage; one that then runs out of memory ends. With the switch off (the default), the base rule applies: `"swap_file": false` under `"performance"` in the settings file switches it off for every game. The other limits and the measured results are in [docs/GUEST-MEMORY-SWAP.md](docs/GUEST-MEMORY-SWAP.md).

### Switches in env.txt

Some switches have no place in the launcher. They are lines in `/data/homebrew/PPSA98515/env.txt`, one `NAME=value` per line. EglantinePS5 reads the file at start; a change applies the next time it opens. The swap switches:

| Switch | Default | Meaning |
|---|---|---|
| `EDEN_SWAP` | `1` | `0`: no swap store |
| `EDEN_SWAP_MIB` | 8192 | Most the store may hold (16384 at most) |
| `EDEN_SWAP_BURST_MIB` | 1024 | Most that may be written at once |
| `EDEN_SWAP_RATE_MIB_HOUR` | 8192 | Refill of the burst, per hour |
| `EDEN_SWAP_START_OVER_HOURS` | 24 | A store with less than a quarter of its size left starts over at a launch this long after it last did; `0`: never |
| `EDEN_SWAP_KEEP_FREE_MIB` | 1024 | Storage space the store does not grow into |
| `EDEN_SWAP_KEEPER` | 0 | `1`: the keeper may write too, once the pool has stayed short for 3 s |
| `EDEN_SWAP_KEEPER_YIELD` | 0 | `1`: the keeper gives `pack_mutex` up between two slots when a thread wants it |
| `EDEN_SWAP_INDEX_BATCH` | 0 | `1`: one `index.bin` write for every slot a call appends |
| `EDEN_SWAP_TIMERS` | 0 | `1`: one `EDEN_SWAP_TIME` line next to each `EDEN_SWAP now` line, with the stage times |
| `EDEN_SWAP_LOG` | 0 | `1`: one `EDEN_SWAP_PASS` line per scanner pass |
| `EDEN_CRAM_SCAN_OFF` | 0 | `1`: stops only the scanner thread's 20 s pass (`ScanPass`); the guest memory service stays on and answers faults |
| `EDEN_SWAP_FAULT_LAST_RESORT_OWN_S` | 0 | Seconds. The own-slot last resort for a written slot's fault handler (`WaitForBlock`, issue #197), on any thread that writes guest memory (a guest core or a renderer host copy), which calls `RecoverMemory` with `driver=false, wait=false`: that wait takes Own slots unwritten for that long (and Clean slots) once a second, up to twice what it still lacks, as `EDEN_SWAP_LAST_RESORT_OWN_S` does for a waiting request. Same risk: unwritten is not unread, so a read slot is unpacked at its next touch and a system call into a no-access slot fails. `0`: off, as before |
| `EDEN_CRASH_GUEST_REFUSAL` | 0 | `1`: the crash report adds a `guest write refused:` line naming the last guest write the service refused (`eden_guest_write_refused`), its address, why (1: it faulted again and again with nothing to change; 2: no block was left for its slot) and its slot state, between `what:` and `where:`; read once at `Install`; off leaves the report as before |
| `EDEN_AUDIO_WINDOW` | 0 | `1`: the AudioOut worker prints one `EDEN_AUDIO_WINDOW` line on stderr about every 5 s, with its output calls, late calls, longest gap in ms, calls that found the queue empty, and zero-filled frames; unset prints nothing |
| `EDEN_PS5_SYSMIX_READY` | 0 | `1`: PS5 AudioOut streams report ready while their AudioOut handle is open and has not failed, so nx2 sysmix output streams open; unset restores the old false readiness |
| `EDEN_IGDB_FACTS` | 0 | `1`: the loading screen shows the year, developer, publisher and platforms from `<hash>.json` next to the game's cover in `covers/`. The console only reads that file; `tools/igdb-fetch.py` fetches it on the Mac with the Keychain credential. Read once at start |
| `EDEN_LOADING_CARD` | 0 | `1`: the host harness (`tools/loading-harness.sh --cover`) composes the per-game loading card on the CPU: the cover on a Switch case in perspective and the facts from `<hash>.json`. Read once at start |
| `EDEN_LOADING_FADE` | 0 | `1`: the loading screen arrives from black over 0.8 seconds, and the featured card makes one short settle movement; reduced motion (Settings > Accessibility) keeps the fade and removes the movement; read once at start. Off, the fade takes 0.5 seconds and the card does not move |
| `EDEN_LOADING_TEXTURE` | 0 | `1`: both graphics backends bind the per-game 1920x1080 loading card to the loading scene, drawn behind the progress drawing; read once at start. Off, or with no card set, the loading scene draws its own backdrop as before |
| `EDEN_UP_PACK_REFUSAL_FIT` | 0 | `1`: after a refused allocation, the recovery asks for twice the refused size, rounded up to 2 MiB, with a floor of 8 MiB |
| `EDEN_UP_PACK_SPARE_BLOCKS` | 0 | 0 to 32: 2 MiB spare blocks kept for the packed store at service start, used only after the pool refuses a destination block; the packed slot's source block refills the bank, and service stop gives it back |

The switches that bound memory and frame work:

| Switch | Default | Meaning |
|---|---|---|
| `EDEN_PIPELINE_KEEP` | 5000 | 0 to 1000000: most built graphics pipelines a session keeps; past it the least recently used are evicted. `0`: off, the limit the memory gives. The boot builds are not limited |
| `EDEN_PIPELINE_PREBUILD` | off | 0 to 1000000: most cached pipelines a boot load admits to the background prebuild; `0` builds each at its first draw |
| `EDEN_PIPELINE_FAIL_MEMO` | off | `1`: a pipeline whose build fails with 256 MiB free in one block is remembered and not built again |
| `EDEN_STAGING_KEEP_FRAMES` | off | Number of recent frames whose staging buffers the cap does not free |
| `EDEN_NX2_IDLE_FLUSH_US` | 100 | Microseconds an idle GPU may wait before the deferred work is flushed |
| `EDEN_NX2_DRAIN_STAMP_AFTER` | on | `0`: a waiting acquire's 1 ms drain valve counts from the poll that drained; unset or `1`: it counts from the end of the drain and its fences |
| `EDEN_PS5_DRAIN_STATS` | off | `1`: logs one line per second with each `DrainSite`'s drain count and wait time, and the per-draw cost of `UpdateViewportsState` and `GraphicsPipeline::ConfigureImpl`; read once at start |
| `EDEN_PS5_SAME_VIEWPORTS` | off | `1`: skips recording viewports when the viewport state did not change since the last draw in the same recorded command buffer state |
| `EDEN_PS5_SAME_CONFIGURE` | off | `1`: skips `GraphicsPipeline::ConfigureImpl` when its inputs did not change since the last draw in the same recorded command buffer state |
| `EDEN_NX2_DMA_DEFER` | off | `1`: a DMA's command-list copies go to the deferred flush |
| `EDEN_RADV_KICK_CPU` | off | CPU number for the driver's kick thread |
| `EDEN_JIT_NO_RUN_TIMER` | off | `1`: the JIT skips the run timers whose counters nothing reads |
| `EDEN_JIT_REENTRY_CACHE` | off | Entries per core in the JIT's own re-entry cache |

`EDEN_PS5_PLACE` takes `Name=cpu` pairs for the threads the app places, now including `HostTiming` and `VSyncThread`.

The other switches of this fork are described in their documents under `docs/`.

### Frame generation

Frame generation shows, between two pictures a game draws, one that is made up from them. A game that runs at 30 FPS then looks like 60. It does not make the game itself faster, it adds a little delay between a button and its effect, and fast motion can show faults in the made-up pictures. It works with the Vulkan renderer.

It is **on by default**, made by **MihawkGen**: the trained network of [PS5_MihawkGen](https://github.com/mihawk-99/PS5_MihawkGen), built in. It works from the two pictures alone, so it needs nothing from you and nothing from the game.

**Frame gen type** picks what makes the pictures: **MihawkGen** (the default), **AMD FSR 3** or **Lossless Scaling**. Lossless Scaling's cannot be included: it needs your own copy of that program.

1. On the PC where Lossless Scaling is installed, find `Lossless.dll` in its folder (with Steam: `steamapps/common/Lossless Scaling`).
2. Copy it to the console as `/data/eglantineps5/user/lossless/Lossless.dll`.
3. Set **Frame generation** to on in **Settings > Video**, or for one game: Triangle on the game in the Library, then **Video**.

Without the file, Lossless Scaling's settings are greyed out and say **Unavailable**.

| Setting | What it does |
|---|---|
| Frame generation | On (default) or off |
| Frame gen type | MihawkGen (default), AMD FSR 3 or Lossless Scaling |
| Frame gen target | The rate to reach: **Auto**, or 60, 90, 120, 144 or 240 Hz |
| Frame gen multiplier | With the target on Auto: 2x, 3x or 4x the game's own pictures |

A game that already fills the output gains nothing from it. When it does not run, the log says why, in the lines that start with `framegen:`.

### Profiles

**Settings > Profiles** lists the people who play on this console, up to eight. Each profile keeps its own save data, its own settings and its own Continue Playing and Recently Played. The game files folder is the console's and is the same for everyone.

- **Cross** plays as the highlighted profile.
- **New profile** adds one. It starts with the settings of the profile that made it, and with no save data.
- **Left and right** change a profile's name.
- **Square**, pressed twice, takes a profile off the list. Its save data stays on the console.

The menu opens with the profile that the PS5 user in front chose last.

### Settings per game

**Settings** holds what every game uses. A game can differ from it: in the Library, press Triangle on the game. Its settings list **Video**, **Performance**, **Audio**, **Controls**, **System** and **Language**. A setting shows **Default** with the value Settings has until you choose another one; going past the last choice comes back to **Default**. A change applies the next time the game starts.

| Kind | What a game can have of its own |
|---|---|
| Video | Renderer, resolution, upscaling filter, refresh rate, FPS overlay, frame generation with its type, target and multiplier |
| Performance | Each of the seven switches |
| Audio | Game volume, mute |
| Controls | Vibration, a button mapping of its own, and a controller type |
| System | RNG seed: with a seed the game is loaded at the same place in memory at every start, which some mods need |
| Language | The language the game is given |

The output resolution, the menu's sounds and the accessibility settings are the same for every game.

### Button mapping

**Settings > Controls > Button mapping** lists the game's buttons with the DualSense button that presses each one. Left and right choose another DualSense button; when another game button had it, the two swap. Square puts every button back. The mapping applies to every controller.

A game can have its own: in its settings, **Controls**, set **Button mapping** to **This game**.

The D-pad, the sticks and the in-game shortcuts do not change. With the usual mapping the touchpad is the game's Minus; the Create button presses whatever the touchpad presses, unless it has a game button of its own.

### Language and accessibility

The launcher follows the language the PS5 is set to: Arabic, Chinese (simplified and traditional), Czech, Danish, Dutch, Finnish, French, German, Greek, Hungarian, Indonesian, Italian, Japanese, Korean, Norwegian, Polish, Portuguese, Romanian, Russian, Spanish, Swedish, Thai, Turkish, Ukrainian and Vietnamese (with the regional variants the PS5 has for French, Portuguese and Spanish), and English otherwise. To use another one, put a file named `language.txt` holding its tag (for example `en-US` or `pt-BR`) in `/data/homebrew/PPSA98515`. The language *games* use is a separate setting, **Settings > Language**.

**Settings > Accessibility** starts with the launcher's **Theme** (Eglantine, Canopy or Slate), its **Accent color**, and three switches: **Larger text**, **High contrast** and **Reduce motion**. There is no screen reader.

### Upgrading from an earlier alpha

Earlier versions read everything from `/data/homebrew/PPSA98515/assets/`. That folder keeps working until you choose a game files folder, and settings are migrated automatically on first launch. Move `assets/keys`, `assets/firmware` and `assets/roms` into any folder, then select it in **Settings > Game files**.

## In-game shortcuts

The touchpad is pressed as a button. On its own, a tap of the touchpad presses the game's Minus button (with the usual [button mapping](#button-mapping)), and a longer press holds it; a shortcut never reaches the game.

| Shortcut | Action |
|---|---|
| Touchpad + R1 | Toggle the performance HUD |
| Touchpad + L1 | End the running game and return to the menu |

## Known issues

- **Ocarina of Time puts everything in shadow after the map screen closes**, unless `EDEN_NX2_TC_KEEP_GPU_DEPTH=1` is set ([#120](https://github.com/sbihaiko/EglantinePS5/issues/120)).
- **Ocarina of Time runs at 15 to 29 FPS in Castle Town**, and slower with many people on the screen ([#43](https://github.com/sbihaiko/EglantinePS5/issues/43)).
- **Ocarina of Time drops frames at area changes.** In a monitored session, 24 of 266 five-second windows fell below 20 FPS, and the worst frames took seconds. In the open field the game held 37 FPS.
- **The memory pool is short under pressure.** The keeper and the swap store hold memory free, at the price of stalls of 0.3 to 4.6 s.
- **Two pipelines have no vertex shader in every session.** Issue [#16](https://github.com/sbihaiko/EglantinePS5/issues/16) tracks them.
- **Mario Kart World:** frames of several seconds remain when a track loads. An hour-long session can still end early before memory went in 64 KiB pieces; an hour has not been tested since.
- **Ending a game with Touchpad + L1** can take several seconds. Some games can still hang on the loading screen.

This is a testing pre-release, not a compatibility guarantee.

## Roadmap

- **FPKG support** - install EglantinePS5 as a fake package, alongside the current homebrew folder install.
- **More performance** - keep demanding games at their target frame rate: the short stutter when a game reaches new areas (the block list, once it has run in more games), heavy cutscenes, and games that run slower in Docked mode than in Handheld.
- **More reliable game loading** - collect a log from a game that hangs while it loads.
- **Game names in the menu's language** - show a game's name for the menu's language, and the name from an installed update.
- **Real Joy-Cons and Pro Controllers (investigation)** - a wired Pro Controller over USB looks more likely than Joy-Cons, which only connect over Bluetooth.
- **Keyboard as a controller** - map a USB keyboard's keys to the game's buttons.
- **DualShock 4 controllers** - use them as players next to the DualSense.
- **Controller type for each player** - choose, for each of the four connected controllers, which controller the game sees.
- **Better OpenGL performance.**
- **More game compatibility.**

## Issues and reports

Problems and ideas go to [GitHub issues](https://github.com/sbihaiko/EglantinePS5/issues). A report that can be acted on has:

- the game and its version (and any update or mod in use);
- the EglantinePS5 version, the PS5 model and system software version, and what the console runs (kstuff-lite or etaHEN, ShadowMountPlus version);
- the renderer, resolution and Performance switches;
- the debug logs, attached as a ZIP: turn on **Settings > Diagnostics > Detailed logging**, make the problem happen again, then zip `/data/eglantineps5/logs` and `/data/eglantineps5/user/log`;
- for a problem at a certain spot in a game, your save data from just before it: Triangle on the game, **Save data**, **Export a copy**, then zip the `save-export/` folder.

**No piracy.** EglantinePS5 is for games you own and dumped yourself. Do not ask for, post or link to game files, keys or firmware, here or in any of the project's channels. Such posts are removed.

## Elevation credits

Filesystem elevation uses [PS5-Lapy-JB-Daemon](https://github.com/ArkSama/PS5-Lapy-JB-Daemon), created by ArkSama. EglantinePS5 follows the cooperative owned-root design and implementation from BlackBearReloaded's Lapy fork, based on [mpereiraesaa's cooperative helper](https://github.com/mpereiraesaa/PS5-Lapy-JB-Daemon). The build pins that source, builds its exact-title one-shot helper without local payload changes, verifies the upstream-generated manifest, and includes the resulting ELF in the release.

## Thanks

Thank you to the people who test EglantinePS5 on their own consoles and report what they find: **Jones** ([X](https://x.com/Jonesskulls), [GitHub](https://github.com/AgentJonesy)), **Phronesis**, **szampan** ([GitHub](https://github.com/heni0xyz)), **BunkinBacon**, **Cold** ([GitHub](https://github.com/JMUtechnologies)), **Bauls Deep** ([GitHub](https://github.com/bawsdeep)) and **OverkillLabs**.

And to the people who contribute code:

- **Mihawk** ([GitHub](https://github.com/mihawk-99)), besides the driver the Vulkan renderer runs on: cheats that can be chosen one by one, the fix for the crash when a game with cheats stops, the driver's shader cache working on the console, and a fix for games that come without control data.
- **quatrixone** ([GitHub](https://github.com/quatrixone)), for the Performance settings and their seven switches, also per game, and for a much faster first compilation of a game's code.
- **Martin Pham** ([GitHub](https://github.com/MartinPham)), for starting a game straight from its path, which is what forwarders use.
- **matschi95** ([GitHub](https://github.com/matschi95)), for the RomM integration and for finding the stutter that log writes caused.
- **v0ltfault** ([GitHub](https://github.com/v0ltfault)), for tracking down why every game ended at its first picture on system software 7.40.
- **gyn7561** ([GitHub](https://github.com/gyn7561)), for bringing frame generation to the PS5.
- **Bauls Deep** ([GitHub](https://github.com/bawsdeep)), for the Nix shell.
- **lunar-me** ([GitHub](https://github.com/lunar-me)), for a correction to the README.
- **EIREXE** ([GitHub](https://github.com/EIREXE)), for the RNG seed per game.

<!-- bbr-footer:start -->
<!-- Generated by ps5-homebrew-dev-protocol/scripts/readme-footer. Edit the template there, not here. -->

## Credits

Built with the [PS5 Payload SDK](https://github.com/ps5-payload-dev/sdk) by John Törnblom (ps5-payload-dev).
Third-party components, authors and licenses are listed in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## License

Copyright © 2026 heydemoura. Based on ProsperoEden, Copyright © 2026 BlackBearReloaded. Licensed under GPL-3.0-or-later; see [LICENSE](LICENSE). Third-party components keep their own licenses. Binary releases are built from the tagged source in this repository.

## Disclaimer

- **No affiliation.** This is an independent homebrew project. It is not
  affiliated with, endorsed by, or sponsored by Sony Interactive Entertainment.
  "PlayStation", "PS5" and related marks are trademarks of Sony Interactive
  Entertainment Inc. This project is not affiliated with or endorsed by the Eden project.
- **No proprietary material.** No Sony SDK, firmware, encryption keys or
  decrypted system modules are included.
- **No warranty.** This project is provided "as is", without warranty of any
  kind, to the extent permitted by law. See sections 15 and 16 of the GPL.
- **Use at your own risk.** Running homebrew requires a modified console, which
  may void its warranty, breach the platform's terms of service, or cause data
  loss.
- **Legal use only.** Use it only with hardware, accounts and content you own.
  This project does not support or enable piracy.

## AI assistance

This project was developed with AI assistance from OpenAI and/or Anthropic tools.
<!-- bbr-footer:end -->

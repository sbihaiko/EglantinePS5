<p align="center">
  <img src="sce_sys/icon0.png" width="128" alt="EglantinePS5 icon">
</p>

<h1 align="center">EglantinePS5</h1>

<p align="center">
  <strong>An unofficial Eden emulator port for PlayStation 5 homebrew</strong>
</p>

EglantinePS5 runs Switch and Switch 2 games on a PlayStation 5 with homebrew enabled. Build **v1.000.004**, a pre-release. It is not affiliated with Sony, Eden or Eglantine.

## What it runs on

| Part | From |
|---|---|
| Emulator core | [Eglantine](https://github.com/Djihads80/Eglantine), a Switch 2 capable fork of [Eden](https://github.com/eden-emulator/mirror) |
| Vulkan driver | [PS5 Mesa](https://github.com/mihawk-99/PS5_Mesa) and [PS5 Vulkan](https://github.com/mihawk-99/PS5_Vulkan) by Mihawk |
| PS5 app foundation | [PS5 Native App Boilerplate](https://github.com/drakmor/ps5-native-app-boilerplate) |
| OpenGL backend | [ps5-opengl](https://github.com/darkxex/ps5-opengl) |
| Swap store design | [PS5_Lichii](https://codeberg.org/mihawk/PS5_Lichii) |
| Performance port | Lichii's Ocarina of Time series |

This repository adds the memory and swap work, the driver guard for broken pipelines, and the Ocarina of Time fixes:

- swap store up to 16 GiB;
- a vertex stage with no shader fails its pipeline build with a log line;
- a failed pipeline is built again after the driver runs out of memory.

## Measured results

Ocarina of Time on a PS5 Pro, 8 and 9 December 2026:

| Session | Switches | Result |
|---|---|---|
| 8 December | `EDEN_SWAP_MIB=12288`, `EDEN_SWAP_BURST_MIB=4096`, `EDEN_SWAP_KEEPER=1` | A later session passed 8 GiB and kept running; before, the app ended at 8192 MiB. |
| 8 December | `EDEN_SWAP_BURST_MIB=4096`, `EDEN_SWAP_KEEPER=1` | 24 of 266 windows fell below 20 FPS; the open field held 37 FPS. |
| 9 December | `EDEN_PIPELINE_KEEP=3000` | Driver memory fell from 3,699 MiB to 1,502 MiB; about 33 FPS at 15 minutes. |
| 9 December | `EDEN_SWAP_BURST_MIB=1024` against 4096 | 2,027 writes took 18 s, about 9 ms each; 2,327 writes at 4096 took 250 s. |
| 9 December | a kept store against an empty one | The empty store ran 5 minutes, with 16 of 43 windows below 20 FPS; the kept store ran 12 minutes, with 8 of 133. The kept session averaged 37.7 FPS. |

Full notes: [docs/CHANGELOG.md](docs/CHANGELOG.md), [docs/GUEST-MEMORY-SWAP.md](docs/GUEST-MEMORY-SWAP.md).

## Features

- **Vulkan renderer (recommended)** on Mihawk's RADV driver; OpenGL also works.
- **Resolution** from 0.5x to 4x with four upscaling filters; 1080p, 1440p or 2160p output; 120 Hz output.
- **Frame generation** between two game pictures, so 30 FPS looks like 60. On by default.
- **Library, eight profiles, per-game settings** and mods.
- **Download sources and save sync** with a RomM server.
- **Four DualSense controllers**, the PS5 keyboard, 29 languages and accessibility settings.
- **Updates from the menu** through [prosperostore.net](https://prosperostore.net/app/PPSA98515/).

## Install

1. Download and extract the release ZIP.
2. Copy the `PPSA98515` folder to `/data/homebrew/PPSA98515`, or to a folder that [ShadowMountPlus](https://github.com/drakmor/ShadowMountPlus/releases/tag/1.7beta4) 1.7beta4+ scans.
3. Make sure the local ELF loader listens on TCP port 9021; menu updates use it. With a ShadowMountPlus older than 1.7beta4, the app falls back to its bundled Lapy helper, sent through the same loader; keep `self-updater.elf` in the app folder.
4. Put your own dumped keys, firmware and games in a game files folder:

```text
<game files folder>/
├── keys/prod.keys            # only for .nsp and .xci
├── firmware/*.nca            # only for .nsp and .xci
├── roms/                     # .nsp, .xci, .nup, or an extracted folder
├── updates/                  # optional
├── mods/<title ID>/          # optional
└── save-import/, ryujinx/, save-export/
```

5. Open **Settings > Game files**, select that folder, and restart the app.

The app keeps its data in `/data/eglantineps5`: settings in `config/`, saves in `user/`, logs in `logs/`, cache and swap in `cache/`. The app and its `env.txt` stay in `/data/homebrew/PPSA98515`.

**Updates.** Once per start the app asks prosperostore.net for a newer release. **Update now** checks the ZIP against the catalog's SHA-256 and installs it. A folder install also works: replace the files in `/data/homebrew/PPSA98515`. The replaced version stays in `previous-version/PPSA98515-backup`.

**Saves and mods.** Triangle on a game, **Save data** imports or exports a save; a save is a folder, so nothing is converted. A mod is a folder in `mods/<title ID>/` with `exefs/`, `romfs/` or `cheats/`; Triangle on the game, **Mods** switches it on. A mod must match the game version in `updates/`. EglantinePS5 does not include or download mods.

**Download sources.** A RomM server's games appear in the Library and download on demand. Write `/data/eglantineps5/config/remote/sources.json` and open **Settings > Downloads**. Downloads need an FTP server on port 2121. The token is plain text, so give it only `platforms.read` and `roms.read`.

**Save sync.** **Settings > Save sync** pairs a profile with a RomM server (5.0.0 or newer) through a QR code. Save data syncs before and after a game, and a replaced save moves to `backup/save-sync/`, the last three per game.

**Build.** Run `make` on Linux (Ubuntu 26.04; WSL works) to build into `dist/`; see [docs/BUILDING.md](docs/BUILDING.md). The core is in `Eglantine/`; the fork's patches are in `tools/eglantine-patches/`.

## Settings

**Performance** trades accuracy for speed, for every game, and each game can have its own values.

| Setting | Key | Default | What it does |
|---|---|---|---|
| Asynchronous shaders | `async_shaders` | on | Draws an effect once its shader is ready; things can be missing for a moment. |
| Reactive flushing | `reactive_flushing` | on | Keeps GPU read-backs exact; off is faster. |
| Compile ahead | `block_list` | off | Recompiles earlier code at start; measured in one game. |
| Faster GPU emulation | `fast_gpu` | off | Lowest GPU accuracy; graphics can be wrong. |
| Faster CPU emulation | `unsafe_cpu` | off | Less exact floating-point math. |
| Faster DMA | `unsafe_dma` | off | Less exact memory transfers to the GPU. |
| Skip CPU invalidation | `skip_invalidation` | off | Textures can be stale. |
| Swap file | `swap_file` | on | Lets a game write memory to storage; off, a game short of memory ends. |

A Switch 2 game (title ID `0400…`) starts with **Faster GPU emulation** on and **Reactive flushing** off; Ocarina of Time starts with **Faster CPU emulation** on. `"gpu_clock"` takes `normal`, `boost`, `overclock` or `fixed`; Mario Kart World gets `fixed`.

**The swap store** holds compressed memory in `cache/swap/`. With the keeper off (the default), it writes only after an allocation fails; `EDEN_SWAP_KEEPER=1` writes once the pool has stayed short for 3 s. It writes at most 1 GiB at once and 8 GiB an hour, never into the last 1 GiB free. The 16,384 value takes 2 MiB more of the heap. Deleting it with no game running is safe. Rules: [docs/GUEST-MEMORY-SWAP.md](docs/GUEST-MEMORY-SWAP.md).

**Switches in `env.txt`.** The app reads `/data/homebrew/PPSA98515/env.txt` at start, one `NAME=value` per line. Every switch is off unless the file sets it.

| Switch | Default | Meaning |
|---|---|---|
| `EDEN_SWAP` | 1 | `0`: no swap store |
| `EDEN_SWAP_MIB` | 8192 | Most the store holds, 16384 at most |
| `EDEN_SWAP_BURST_MIB` | 1024 | Most written at once |
| `EDEN_SWAP_KEEPER` | 0 | `1`: the keeper may write too |
| `EDEN_PIPELINE_KEEP` | off | Most pipelines a session keeps |
| `EDEN_PIPELINE_PREBUILD` | off | Most cached pipelines a boot prebuilds |
| `EDEN_NX2_PORT_PHASE9` … `PHASE14` | off | One phase of the Lichii port each; not measured on a console |

Other switches are in their documents under `docs/`.

**Frame generation** is on by default through MihawkGen. **Frame gen type** picks MihawkGen, AMD FSR 3 or Lossless Scaling; Lossless Scaling needs your `Lossless.dll` in `user/lossless/`.

**Profiles and shortcuts.** Up to eight profiles keep their own saves and settings. In the Library, Triangle on a game sets Video, Performance, Audio, Controls, System and Language for that game. Touchpad + R1 toggles the performance HUD; Touchpad + L1 ends the game.

## Known issues

- **Ocarina of Time drops frames at area changes.** 24 of 266 windows fell below 20 FPS; the open field held 37 FPS.
- **The pool is short under pressure.** The store holds memory free at the price of stalls of 0.3 to 4.6 s.
- **Two pipelines have no vertex shader in every session.** [#16](https://github.com/sbihaiko/EglantinePS5/issues/16) tracks them.
- **Mario Kart World** has frames of several seconds when a track loads, and some games hang on the loading screen. Before memory went in 64 KiB pieces, the store wrote 2.2 to 2.5 GiB in 30 minutes; it now writes 0.5 to 0.9 GiB. An hour-long session has not been measured since.

This is a testing pre-release, not a compatibility guarantee.

## Roadmap

- Better performance on heavy scenes and at area changes.
- FPKG install, alongside the folder install.
- Keyboard and DualShock 4 support, and a controller type for each player.
- Better OpenGL performance and more game compatibility.

## Issues and reports

Open a [GitHub issue](https://github.com/sbihaiko/EglantinePS5/issues) with the game and version, the app version, the PS5 model and system software, the renderer and switches, and a ZIP of `/data/eglantineps5/logs` after **Settings > Diagnostics > Detailed logging**.

**No piracy.** Use only games you own and dumped yourself. Do not ask for, post or link to game files, keys or firmware.

## Thanks

All credit for the emulator core belongs to the Eglantine and Eden projects and their contributors.

Filesystem elevation follows [PS5-Lapy-JB-Daemon](https://github.com/ArkSama/PS5-Lapy-JB-Daemon) by ArkSama.

| Contributor | Contribution |
|---|---|
| Mihawk | the RADV driver, per-cheat switches, the console shader cache, and control-data fixes |
| quatrixone | the Performance switches and faster first compilation |
| Martin Pham | starting a game from its path, which forwarders use |
| matschi95 | the RomM integration and the log-write stutter fix |
| gyn7561 | frame generation on the PS5 |
| v0ltfault | the 7.40 first-picture fix |
| EIREXE | the RNG seed per game |
| Bauls Deep | the Nix shell |

Testers: Jones, Phronesis, szampan, BunkinBacon, Cold, Bauls Deep and OverkillLabs.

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

# Odyssey, Mega Drive, and Super Nintendo links on the PS5 home screen

This page records how 97 games got their own tiles on the PS5 home screen. Each
console's tiles are visible to one console user. The process is that of
[NES-HOME-LINKS.md](NES-HOME-LINKS.md). This page gives only the differences.

The state is that of 2026-12-22. The page names no console account. The art and the
scripts are not in this repository. They are in the local working folders
`ps5-odyssey-links`, `ps5-megadrive-links`, and `ps5-supernintendo-links`.

## Differences from the NES links

| Part | Odyssey | Mega Drive | Super Nintendo |
|---|---|---|---|
| Games | 17 | 40 | 40 |
| Title ids | `PPSA99040` to `PPSA99056` | `PPSA98900` to `PPSA98939` | `PPSA98940` to `PPSA98979` |
| Core | `o2em` | `genesis_plus_gx` | `snes9x` |
| ROM folder in `/mnt/usb1/retroarch/` | `odyssey2` | `genesis` | `snes` |
| Analog stick file in `config/` | `O2EM/O2EM.cfg` | `Genesis Plus GX/Genesis Plus GX.cfg` | `Snes9x/Snes9x.cfg` |

## The Odyssey core

The RetroArch package had no Odyssey core. The `o2em` core was built from
`libretro-o2em` commit `14629e9` with the PS5 payload SDK. The core needs the BIOS file
`o2rom.bin` in the RetroArch system folder.

## Consoles without tiles

No ROM was found on the drives for the Saturn, PlayStation, Nintendo 64, Dreamcast,
GameCube, Xbox, and Wii. Those consoles have no tiles.

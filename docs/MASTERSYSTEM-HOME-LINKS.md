# Master System links on the PS5 home screen

This page records how 40 Master System games got their own tiles on the PS5 home
screen, visible to one console user. The process is that of
[NES-HOME-LINKS.md](NES-HOME-LINKS.md). This page gives only the differences.

The state is that of 2026-12-22. The page names no console account. The art and the
scripts are not in this repository. They are in the local working folder
`ps5-mastersystem-links`.

## Differences from the NES links

| Part | Master System |
|---|---|
| Title ids | `PPSA99060` to `PPSA99099`, all in use |
| Core | `genesis_plus_gx` |
| ROM | `/mnt/usb1/retroarch/mastersystem/<name>.sms`, not copied |
| Analog stick | `config/Genesis Plus GX/Genesis Plus GX.cfg` |
| Catalog key | `mastersystem-<slug>` |

The core also runs other Sega consoles. The analog stick setting applies to all of them.

## Art

Some original covers are weak at 3840x2160. For those games, use the art of a remake,
a sequel, or a later collection. Look for these editions on LaunchBox first. Keep the
logo of the Master System game, so that the tile still names the right game.

## Evidence

- `check.py` found no problem in the files, ROM paths, and icons of the 40 tiles.
- The 40 tiles are visible to the one user and to no other user.
- No game has been started from its tile yet. The analog stick has not been tested.

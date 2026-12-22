# NES links on the PS5 home screen

This page records how 43 NES games got their own tiles on the PS5 home screen,
visible to one console user. The process is that of
[ATARI-HOME-LINKS.md](ATARI-HOME-LINKS.md). This page gives only the differences.

The state is that of 2026-12-22. The page names no console account: `<uid>` is the
10-digit local id of the one user who sees the tiles. The art and the scripts are
not in this repository. They are in the local working folder `ps5-nes-links`.

This page replaces the earlier brief for the same games. The brief planned the ids
`PPSA99240` to `PPSA99279` and copied ROMs. Neither is in use.

## Differences from the Atari links

| Part | NES |
|---|---|
| Title ids | `PPSA99100` to `PPSA99142`, all in use |
| Core | `fceumm` |
| ROM | Stays on the USB drive. The tile stores an absolute path. |
| Art source | LaunchBox, "Nintendo Entertainment System" entries only |

`forward.txt` for one game:

```
--rom
/mnt/usb1/retroarch/nes/Bionic Commando.nes
--core
fceumm
--exit-after-game
```

The drive number can change at each boot. `retro_links` then corrects the path in
each tile. See [USB-DRIVE-LINKS.md](USB-DRIVE-LINKS.md).

## Scripts

| Script | Use |
|---|---|
| `games.json` | One entry per game: title id, ROM, credits, text, colours, logo, and icon crop |
| `lbi.py` | Downloads all images of a game's LaunchBox **images** page and makes a contact sheet |
| `pano.py` | Crops the source and puts it on the right of a 3840x2160 canvas |
| `drop.py` | Moves the art below the icon row |
| `over.py` | Draws the icon row over the backgrounds, to check them |
| `nes1.py compose`, `nes1.py deploy` | Makes the background and the icon; creates and registers the tile |
| `upd.py` | Replaces the art of an installed tile in its three folders, with readback |
| `rules.py` | Writes this user's lines in the `visd` rules |
| `check.py` | Checks files, ROMs, and visibility of all tiles |

The LaunchBox images page has scans of up to 1500x2100 pixels. The details page has
fewer images. Send one request at a time, because the site answers 429 to parallel
requests.

## Art rules

1. Keep faces below 25% of the screen height. The icon row covers 12% to 24%.
2. Run `over.py` before you publish a background. Without it, 26 of the 40
   backgrounds had a face or a main figure too close to the icons.
3. When the art is too high, add the game to `drop.py`. The script moves the art
   down and fills the top with a blurred, darker mirror of it.
4. Give the icon its own source with `icon_src` when the background crop is not
   centred or cuts a head. The best crop has a width of 1.46 times its height.
5. Use a logo that is wide and flat. A tall logo is hard to read in the icon. The
   Bubble Bobble logo was cut into its two words and set in one line for this.

## Visibility

The rules file has two lines for this user. They do not change the lines of other
users:

```
only <uid> PPSA99100 PPSA99101 ...
hide <uid> PPSA99169 PPSA98515 PPSA98766 NPXS40075 NPXS40047 PPSA99177 ORBT00001
```

The `hide` line covers RetroArch, EglantinePS5, DriftCheck, Media Gallery,
PlayStation Store, and Orbit Store.

The sheet filter ([TILE-FILTER.md](TILE-FILTER.md)) lists the tiles too. Each tile has
a sheet row and a catalog line, `tile nes-<slug> <title id>`. The row has `1` for the
one user and `0` for all others. The filter reads the catalog once at its start, so
restart it after each change to the catalog.

## Analog stick

The left analog stick moves the character. The core file
`config/FCEUmm/FCEUmm.cfg` in the RetroArch folder has this line for players 1 to 8:

```
input_player1_analog_dpad_mode = "1"
```

## Evidence

- `check.py` found no problem in the files, ROM paths, and icons of the 43 tiles.
- The 43 tiles are visible to the one user and to no other user.
- The owner started two of the games from their tiles. The other 41 have not been
  started yet.
- The analog stick setting has not been tested in a game yet.

# Atari 2600 links on the PS5 home screen

This page records how 38 Atari 2600 games got their own tiles on the PS5 home
screen. It covers the links, the art, the loading screen, and the hidden icons.
It also lists the art that still needs work, and why.

The state is that of 2026-12-22. The page names no console account:
`<uid>` is the 10-digit local id of the one user who sees the tiles. `<ps5>` is
the console address.

The scripts and sources are not in this repository. They are in the local
working folder `ps5-atari-links`. Script names below refer to that folder.

> **Reminder: 13 backgrounds are still provisional.** Improve them when the Gemini
> image limit resets: Asteroids, Berzerk, Boxing, Decathlon, Defender, Donkey Kong,
> Elevator Action, Mario Bros., Montezuma's Revenge, Moon Patrol, Pitfall II,
> Robot Tank, and Video Pinball. See [Art that still needs work](#art-that-still-needs-work)
> for the defects and the steps. Remove each game from this list when its new art is
> on the console.

## Overview

| Part | What does it |
|---|---|
| Tile | A small app in `/data/homebrew/PPSA99xxx/` with its own icon and background |
| Emulator | RetroArch (`PPSA99169`) with the Stella core |
| Launcher | `eboot.bin` and `launch.elf` in each tile; they start RetroArch with the game |
| Registration | ShadowMountPlus, HTTP API on port 10101 |
| Visibility | `visd.elf`, a daemon that applies a rules file to the home screen database |

Title ids in use: `PPSA99148` to `PPSA99167`, `PPSA99170` to `PPSA99176`,
`PPSA99178` to `PPSA99187`, and `PPSA99189`. `PPSA99177` is the Orbit Store,
not a game.

## Create a link

`games.json` holds one entry per game: title id, title, ROM file, programmer,
year, publisher, short text, colours, and icon crop. `one.py deploy <game>` does
these steps:

1. Check that the title id is free, in `/data/homebrew` and in the API's list.
2. Copy the ROM to `content/atari2600/` in the RetroArch folder.
3. Create the tile folder with the files below.
4. Read every uploaded file back and compare it byte for byte.
5. Register the folder with `POST /api/v1/manual/add`.
6. Poll `POST /api/v1/games` until the title shows `installed: true`.

| File | Content |
|---|---|
| `eboot.bin`, `launch.elf`, `sce_module/libc.prx` | The launcher, the same in every tile |
| `forward.txt` | Launch arguments, one per line |
| `sce_sys/param.json` | RetroArch's file with a new title id, content id, and name |
| `sce_sys/icon0.png` | Icon, 512x512 |
| `sce_sys/pic0.dds`, `sce_sys/pic1.dds` | Background, 3840x2160, BC7; both files are the same image |

`forward.txt` for one game:

```
--rom
atari2600/Mouse Trap (1987).bin
--core
stella
--exit-after-game
```

ROMs come from the owner. Each new ROM is identified by its MD5 in Stella's
game database, which also confirms the publisher, year, and programmer. The page
shows "Não creditada" when no source names the programmer.

**FTP detail.** The console's FTP server decrypts executables on download. Send
`SELF` until the server answers "disabled" before you read an `eboot.bin`. A
decrypted copy does not start when it is written back.

**Update an installed tile.** The console keeps three copies of the art. Write
all three:

- `/data/homebrew/<id>/sce_sys/`
- `/user/app/<id>/sce_sys/`
- `/user/appmeta/<id>/`

## Art

### Layout

The console draws its own interface over the background, so the layout leaves
room for it. Coordinates are for 3840x2160.

| Element | Position | Reason |
|---|---|---|
| Game title | Centre at x 935, y 445 | Behind the icon row. The title appears when the icons leave at launch. |
| Credits and text | x 240 to 1640, y 620 to 1370 | Free area between the icons and the game name |
| Dark shade | Left side, fades out to the right | Keeps the white text readable |
| Art | Right side, main face below y 580 | The icon row crosses the whole screen at y 330 to 560 |

The text has at most three lines. `one.py compose <game>` stops when it does not
fit. The script also prints the brightness behind the text and the console's
interface.

The icon has a title band on top, five coloured stripes, and the main character
below. The `icon` field sets the crop: horizontal centre, top, and height, as
fractions of the background.

### Sources

Box scans, logos, and fan art come from the LaunchBox Games Database. The
publisher's logo is used when a clean one exists. Other titles use Futura.

### How the images were improved

1. **Vector tracing.** Flat-colour art was traced to SVG and rendered in 4K:
   Pitfall, River Raid, Seaquest, Keystone Kapers, MegaMania, Freeway, and
   Plaque Attack. This removes the scan noise and gives sharp outlines.
   Painted art stays as an image, because tracing destroys its texture.
2. **Panorama with an image model.** A box is portrait and the screen is 16:9.
   The model received the scan on the right of a grey 16:9 canvas and extended
   the scene to the left. The prompt listed every element to keep, and asked for
   no text, logo, or frame. Each result needs a comparison with the original,
   because the model can drop an element. Seaquest lost its shark in one version.
3. **Composition by hand.** Pac-Man, Popeye, E.T., Smurf, Mouse Trap,
   Mr. Postman, and Maze Craze were cropped, cleaned, and extended with Python
   scripts. Examples: a painted hill covers the sticker on the Smurf box, and a
   mirrored copy of the cheese extends Mouse Trap.
4. **Clean-up.** A median filter removes print dots. An unsharp mask restores
   the edges after the enlargement. A smooth fade replaces the hard edge between
   the art and the dark area.
5. **Proportions.** Some LaunchBox images are stretched. Compare each one with a
   second scan of the same box before use. This corrected E.T., Pac-Man, and
   Maze Craze.

## Loading screen

### Problem

A tile cannot start another title. It sends `launch.elf` to the console's ELF
loader (port 9021), and that payload starts RetroArch. This had two faults:

- **The second launch failed.** RetroArch was requested while the previous title
  was still being released. The launch call returned `0x80940033` ("Device busy").
- **The home screen appeared in between.** The tile closed itself first, so
  nothing covered the time until RetroArch opened. It looked like a failure.

### Fix

1. `eboot.bin` sends the payload and stays open under its splash screen. It
   closes itself only when the switch does not happen.
2. `launch.elf` waits 3 seconds, so that the tile's own start is over.
3. `launch.elf` starts RetroArch over the open tile. The console closes the tile
   as it switches, so the home screen does not show.
4. A busy answer is retried, up to three attempts in total.
5. If another title has the screen by then, the payload starts nothing.

To hide RetroArch's own loading screen, `launch.elf` also does a picture swap:

1. It writes the game's background over RetroArch's six picture copies.
2. RetroArch starts and shows the game's art as its splash screen.
3. It restores RetroArch's picture 12 seconds after the launch.

The original picture is in `forwarder/own-splash.dds` in the RetroArch folder.
A `splash-owner` file names the latest launch, so an older launch does not
restore the picture too early.

| Check | Result |
|---|---|
| Host tests (`test_relaunch.py`) | 13 pass |
| No home screen between the tile and RetroArch | Confirmed on the console |
| Picture swap | Installed; not yet confirmed on the console |

**Update order.** When RetroArch closes, its daemon copies its own launcher pair
over every tile. Update the pair in RetroArch's `forwarder/` folder first, then
the tiles. A RetroArch update can restore the old pair. `relaunch3/rollback.py`
restores the previous version.

## Atari 50

Atari 50 (`PPSA99209`) is a Switch game that EglantinePS5 (`PPSA98515`) runs. Its
tile uses the same methods, with these differences.

**Art.** The background is the wizard painting from the game's title screen, by
Cliff Spohn. No clean copy is large enough, so `atari50/reg.py` and `fuse.py`
align and merge three versions of the same painting:

| Version | Used for |
|---|---|
| Complete painting, 800x630 | Colour and overall shape |
| Capture of the title screen, 2000x1125 | Detail at the sides, away from the logo and text |
| 1981 catalog scan, 1280x1809 | Detail in the centre, where the capture has the logo |

The icon did not change.

**Launcher.** It is a separate build of the same source. It starts `PPSA98515`
and swaps EglantinePS5's splash picture for the game's art.

- The files are `eden-args.txt` and `eden-launch.elf`. Do not use the name
  `forward.txt`: RetroArch's daemon would replace the launcher with its own.
- EglantinePS5's `pic0.dds` and `pic1.dds` differ. The launcher restores each one,
  from `own-splash.dds` and `own-splash-1.dds` in EglantinePS5's `forwarder/` folder.
- After an EglantinePS5 update that changes these pictures, save the two copies again.
- `forwarder.json` stays, because EglantinePS5 uses it to recognise its links.

The 13 host tests pass. The launch is not yet confirmed on the console.

## Hidden icons

### How the console stores visibility

The home screen reads `/system_data/priv/mms/app.db`, a SQLite database. Each
user has a table `tbl_iconinfo_<uid>`, and each icon has a `visible` column.
With `visible = 0` the icon does not show. The app stays installed.

A single change does not last. When a game starts, the console sets its tile to
`visible = 1` for every user.

### The `visd` daemon

`visd.elf` starts from `autoload.txt` and applies
`/data/eglantineps5/tile-filter/visd-rules.txt`:

```
# hidden for every user except this one
only <uid> PPSA99148 PPSA99149 ...
# hidden for this user
hide <uid> PPSA99169 PPSA98766 PPSA98515 NPXS40075 ...
```

| Rule | Used for |
|---|---|
| `only` | The 38 games and Atari 50 (`PPSA99209`) |
| `hide` | RetroArch, DriftCheck, EglantinePS5, Media Gallery, PlayStation Store, and Orbit Store |

The daemon watches the database and corrects it a few seconds after a change. It
has these limits, because the database belongs to the system:

- It only changes `visible` from 1 to 0. It never shows an icon or deletes a row.
- It saves a checked copy of the database before its first write.
- It accepts `PPSA` titles, plus a fixed list of other icons in `hide` rules:
  Media Gallery (`NPXS40075`), PlayStation Store (`NPXS40047`), and the two
  Orbit Store icons (`PPSA99177` and `ORBT00001`). An `only` rule cannot name
  them, because it would hide them for all other users.
- A rules file with an error is refused as a whole. The last good rules stay.
- After eight corrections of one icon in ten minutes, it pauses that icon for an
  hour. This prevents a fight with another program.

To change the rules, edit the file. The daemon loads it again by itself. To stop
the daemon, create a file named `visd-stop` in the same folder. To show an icon
again, remove it from the rule, and then set `visible = 1`.
`vis.elf undo` does this for a `PPSA` title, from a small journal file.

The daemon has not been tested after rest mode.

## Art that still needs work

Thirteen backgrounds are provisional. The image model reached its daily limit
before their panoramas were made. Until then they use the box scan on the right
and a blurred copy of it on the left. They work, but they show these defects:

| Game | What is wrong |
|---|---|
| Boxing | The black cartridge band covers the lower right corner |
| Decathlon | Cut box title, box text, a round sticker, and a handwritten signature |
| Defender | The coloured sticker band, the Atari logo, and the copyright line |
| Mario Bros. | The "Exciting two-player action" label and the box edge |
| Donkey Kong | Remains of the box title at the top |
| Video Pinball | The cartridge code and the box edge at the right |
| Berzerk | A faint Atari logo in the shade |
| Pitfall II | The figure is small, with empty space around it |
| Elevator Action | The scene ends at the scan's edge; the left side is only a blur |
| Asteroids, Montezuma's Revenge, Moon Patrol, Robot Tank | The left side is only a blur |

Four finished backgrounds can also improve, with lower priority:

| Game | What is wrong |
|---|---|
| Mr. Postman | The only clean scan is about 500 pixels wide, so the 4K image is soft |
| Mouse Trap | The mirrored cheese shows a symmetrical pattern |
| Maze Craze | The dark shade covers part of the robber |
| Super Breakout | The rainbow band runs behind the title |

### Next steps

1. Generate the 13 panoramas when the image model's limit resets.
2. Compare each panorama with the original scan. Check that no element is
   missing and that the proportions are right.
3. Run `one.py compose <game>` and look at the result at full size.
4. Publish with `apply3.py <title id> <game>` and `icon.py <game>`.
5. Confirm the picture swap on the console, for RetroArch and for Atari 50.

# NES links on the PS5 home screen (Nitendinho)

This page is the brief for the agent that built the Atari 2600 links
(`ATARI-HOME-LINKS.md`). It asks for the same result for the NES: 40 games, each
with its own tile, shown only to the user Nitendinho. Read the Atari page first.
This page lists only what is different.

The state is that of 2026-12-22. `<uid>` is the 10-digit local id of the user
Nitendinho. The sheet column `Nitendinho | <9 digits>` gives it.

## Owner decisions

- 40 games, not all 82 ROMs: "os 40 melhores".
- The art gets the same treatment as the Atari tiles: "Igual ao Atari".
- Only Nitendinho sees the tiles. The Atari agent does the work.

## What stays the same

| Part | Atari | NES |
|---|---|---|
| Tile | `/data/homebrew/PPSA99xxx/` | Same |
| Emulator | RetroArch (`PPSA99169`) with Stella | RetroArch with an NES core |
| Launcher | `eboot.bin` and `launch.elf` | Same files, same picture swap |
| Registration | ShadowMountPlus, port 10101 | Same |
| Art | Layout, sources and clean-up of the Atari page | Same |

## What is different

1. **Core.** Use an NES core that the RetroArch build on the console has. Check
   the cores folder first. Prefer `fceumm`, then `nestopia`, then `mesen`. Start
   one game by hand before the first deploy.
2. **ROMs.** The ROMs are on the RetroArch USB drive in `retroarch/nes/`. Copy
   each selected ROM to `content/nes/` in the RetroArch folder, as `one.py`
   does for `content/atari2600/`. `forward.txt` then reads:

   ```
   --rom
   nes/<file>.nes
   --core
   <core>
   --exit-after-game
   ```

3. **Identification.** Stella's database does not cover the NES. Identify each
   ROM by its MD5 or CRC in the libretro NES database (No-Intro). The same
   source confirms the title, publisher and year.
4. **Visibility.** Do not use `visd`, and add no rule to `visd-rules.txt`. The
   sheet filter (spec #195) owns visibility now. Give the coordinator one row per
   game: `game_key` `nes-<slug>`, `system_or_core` `nes`, the title id. The
   coordinator adds the sheet row with 1 for Nitendinho only, and the catalog
   line `tile nes-<slug> <title id>`. Issue #256 also hides from Nitendinho
   every game tile that the sheet does not list.
5. **Title ids.** Use `PPSA99240` to `PPSA99279`. They were free on 2026-12-22.
   `one.py` checks each id again before it deploys.

## Selection

Title id and ROM file on the USB drive. One file name ends with a space before
`.nes`: keep the exact name.

| Title id | ROM |
|---|---|
| `PPSA99240` | `Super Mario Bros 1.nes` |
| `PPSA99241` | `Super Mario Bros 2.nes` |
| `PPSA99242` | `Super Mario Bros 3.nes` |
| `PPSA99243` | `Zelda, The Legend.nes` |
| `PPSA99244` | `Zelda, The Adventure of Link.nes` |
| `PPSA99245` | `Metroid.nes` |
| `PPSA99246` | `Kid Icarus.nes` |
| `PPSA99247` | `Mega Man 1.nes` |
| `PPSA99248` | `Mega Man 2.nes` |
| `PPSA99249` | `Mega Man 3.nes` |
| `PPSA99250` | `Mega Man 4.nes` |
| `PPSA99251` | `Castlevania 1.nes` |
| `PPSA99252` | `Castlevania 3.nes` |
| `PPSA99253` | `Ninja Gaiden 1.nes` |
| `PPSA99254` | `Ninja Gaiden 2.nes` |
| `PPSA99255` | `Punch-Out, Mike Tyson .nes` |
| `PPSA99256` | `Kirby's Adventure.nes` |
| `PPSA99257` | `Duck Tales.nes` |
| `PPSA99258` | `Chip 'n Dale Rescue Rangers.nes` |
| `PPSA99259` | `Battletoads.nes` |
| `PPSA99260` | `Teenage Mutant Ninja Turtles 2.nes` |
| `PPSA99261` | `Final Fantasy.nes` |
| `PPSA99262` | `Dragon Warrior 3.nes` |
| `PPSA99263` | `Crystalis.nes` |
| `PPSA99264` | `Bubble Bobble.nes` |
| `PPSA99265` | `Tetris.nes` |
| `PPSA99266` | `Dr. Mario.nes` |
| `PPSA99267` | `Excitebike.nes` |
| `PPSA99268` | `River City Ransom.nes` |
| `PPSA99269` | `Bionic Commando.nes` |
| `PPSA99270` | `Metal Gear.nes` |
| `PPSA99271` | `Double Dragon, The Revenge.nes` |
| `PPSA99272` | `Galaga.nes` |
| `PPSA99273` | `Gradius.nes` |
| `PPSA99274` | `Little Samson.nes` |
| `PPSA99275` | `Faxanadu.nes` |
| `PPSA99276` | `Adventures of Lolo 3.nes` |
| `PPSA99277` | `Rad Racer.nes` |
| `PPSA99278` | `Ice Climber (U).nes` |
| `PPSA99279` | `Wizards & Warriors 1.nes` |

## Steps

1. Confirm the core (item 1 above). Start one game by hand.
2. Add the 40 entries to a `games.json` for the NES. Identify each ROM.
3. Deploy one tile and check the launch, the picture swap and the art on the console.
4. Send the coordinator the rows for the sheet and the catalog.
5. Deploy the other 39 tiles.
6. Make the art, as for the Atari tiles.
7. Write the result on this page: what worked, what still needs work.

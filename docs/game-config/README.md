# Recommended per-game configuration

One `.env` file for each game in the library. The file is the per-game switch file of
`docs/GAME-ENV-FILE.md`: the name is the game's title ID and the format is the `env.txt`
format, one `NAME=VALUE` line for each switch. The first comment line of each file names its
class.

## How to apply

Copy the file to the console as `/data/eglantineps5/config/games/<TITLE_ID>.env` (FTP, port 2121).
The app reads the file at the launch of the game: close and open the game again after a
change. `tools/game-config-sync.py` reads the console files back into this directory; `--push`
copies the files here to the console.

`EDEN_ENV_GAME_FILE=1` in `env.txt` turns the feature on. A switch that the app reads once at
start cannot change per game; `docs/GAME-ENV-FILE.md` names the list.

## Classes

- **Confirmed**: the owner ran the game on the console with these switches.
- **Test**: the owner runs this A/B now; not confirmed yet.
- **Probable**: the game shares the family or engine of a confirmed title. The same
  switches are the most likely fit, but the owner has not tested this title.
- **Probable (memory)**: a 3D title. Memory profile measured on Ocarina of Time and Mario Kart
  World (#173), not confirmed for this title.
- **Probable (party)**: a party/co-op title. Same four texture switches off as Moving Out 2
  (#190), not confirmed for this title.
- **Probable (moon)**: same developer and engine as To the Moon (#150), not confirmed for this title.
- **Switch 2**: program id `0400...`. Task/mesh draws take the compute fallback (#178).
- **Default**: no confirmed switch; the game runs with the `env.txt` values.

## Files

| Title ID | Game | Class | Issue | Summary |
|---|---|---|---|---|
| `0100000000010000` | Super Mario Odyssey | memory | #173 | Probable (#173 family): memory profile, not confirmed for this title. |
| `010012101468C000` | Metroid Prime REMASTERED | memory | #173 | Probable (#173 family): memory profile, not confirmed for this title. |
| `010015100B514000` | Super Mario Bros. Wonder Switch 2 Edition | memory | #173 | Probable (#173 family): memory profile, not confirmed for this title. |
| `01001F5010DFA000` | Pokémon Legends: Arceus | memory | #173 | Probable (#173 family): memory profile, not confirmed for this title. |
| `010028600EBDA000` | Super Mario 3D World + Bowser's Fury | memory | #173 | Probable (#173 family): memory profile, not confirmed for this title. |
| `010035101E1CC000` | PICO PARK 2 | party |  | Probable (#190 family): same four texture switches off, not confirmed for this title. |
| `010036700F83E000` | To the Moon | confirmed | #150 | `EDEN_SWAP_REUSE=0`, `EDEN_NX2_TC_KEEP_GPU_DEPTH=0`, `EDEN_NX2_TC_GPU_DROP_WRITEBACK=0`. |
| `010036B0034E4000` | Super Mario Party | party | #190 | Probable (#190 family): same four texture switches off, not confirmed for this title. |
| `010042C011476000` | Unrailed! | party |  | Probable (#190 family): same four texture switches off, not confirmed for this title. |
| `01004EA00DF70000` | PICO PARK | party |  | Probable (#190 family): same four texture switches off, not confirmed for this title. |
| `0100512010728000` | Totally Reliable Delivery Service | party |  | Probable (#190 family): same four texture switches off, not confirmed for this title. |
| `010051C0134F8000` | Dragon Ball Z: Kakarot | memory | #173 | Probable (#173 family): memory profile, not confirmed for this title. |
| `010065D018172000` | Moving Out 2 | test | #190 | In test (#190): four texture switches off. |
| `01006D00241E6000` | Unrailed 2: Back on Track | party |  | Probable (#190 family): same four texture switches off, not confirmed for this title. |
| `010075001CDAA000` | Tools Up! Ultimate Edition | party |  | Probable (#190 family): same four texture switches off, not confirmed for this title. |
| `01007EF00011E000` | The Legend of Zelda: Breath of the Wild | confirmed | #173, #190 | Confirmed on 2026-12-26: `EDEN_NX2_CLEAR_FIXES=1` in the game file, and the per-game Performance switches `fast_gpu`, `unsafe_dma`, `skip_invalidation` and `async_shaders` off, `reactive_flushing` on, `block_list` off. |
| `01008D400A584000` | Keep Talking and Nobody Explodes | party |  | Probable (#190 family): same four texture switches off, not confirmed for this title. |
| `010093F00E818000` | Tools Up! | party |  | Probable (#190 family): same four texture switches off, not confirmed for this title. |
| `010099801870E000` | Atari 50: The Anniversary Celebration | default |  | No confirmed switches; runs with `env.txt` values. |
| `01009B900401E000` | Overcooked Special Edition | party |  | Probable (#190 family): same four texture switches off, not confirmed for this title. |
| `0100ADD00E17E000` | Heave Ho | party |  | Probable (#190 family): same four texture switches off, not confirmed for this title. |
| `0100C4C00E73E000` | Moving Out | test | #190 | In test (#190): four texture switches off. |
| `0100DCA0064A6000` | Luigi's Mansion 3 | memory | #173 | Probable (#173 family): memory profile, not confirmed for this title. |
| `0100DF3009730000` | Catastronauts | party |  | Probable (#190 family): same four texture switches off, not confirmed for this title. |
| `0100E2B012056000` | KeyWe | party |  | Probable (#190 family): same four texture switches off, not confirmed for this title. |
| `0100E65002BB8000` | Stardew Valley | default |  | No confirmed switches; runs with `env.txt` values. |
| `0100F260274C4000` | A Bird Story | moon |  | Probable (#150 family): same three switches off, not confirmed for this title. |
| `0100F28011892000` | Overcooked All You Can Eat | party |  | Probable (#190 family): same four texture switches off, not confirmed for this title. |
| `0100F2C0115B6000` | The Legend of Zelda: Tears of the Kingdom | memory | #173 | Probable (#173 family): memory profile, not confirmed for this title. |
| `0100F43008C44000` | Pokémon Legends: Z-A | memory | #173 | Probable (#173 family): memory profile, not confirmed for this title. |
| `04003F40232DE000` | Hyrule Warriors: Age of Imprisonment | confirmed | #178 | `EDEN_NX2_FORCE_MESH_FALLBACK=1`. |
| `0400486024DEC000` | The Legend of Zelda: Ocarina of Time | confirmed | #120 | `EDEN_NX2_TC_KEEP_GPU_DEPTH=1`; the rest is the launch default of the title. |
| `0400A3A01EE4C000` | Pokémon Pokopia | mesh | #178 | Switch 2 title: `EDEN_NX2_FORCE_MESH_FALLBACK=1`; the title-ID default already sets it. |
| `0400C3F00006E000` | Mario Kart World | confirmed | #153, #173, #178 | Mesh fallback, memory profile, texture-array upload of 8 MiB, and the port switches off. |
| `0400E88025B1A000` | StarFox | mesh | #178 | Switch 2 title: `EDEN_NX2_FORCE_MESH_FALLBACK=1`; the title-ID default already sets it. |

A file without a line for a switch keeps the `env.txt` value of that switch.

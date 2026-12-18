# Recommended per-game configuration

One file for each game. Each file holds the switches that the owner runs with that game on the
console. The file is the per-game switch file of `docs/GAME-ENV-FILE.md`, so the name is the
game's title ID and the format is the `env.txt` format: one `NAME=VALUE` line for each switch.

## How to apply

Copy the file to the console as `/data/eglantineps5/config/games/<TITLE_ID>.env` (FTP, port 2121).
The app reads the file at the launch of the game. The switches apply over `env.txt` for that game
only, and the session restores them when the game ends. Close and open the game again after a
change.

`EDEN_ENV_GAME_FILE=1` in `env.txt` turns the feature on. A switch that the app reads once at
start cannot change per game; `docs/GAME-ENV-FILE.md` names the list.

## Files

| Title ID | Game | Issue | Summary |
|---|---|---|---|
| `010036700F83E000` | To the Moon | #150 | Turns off `EDEN_SWAP_REUSE`, `EDEN_NX2_TC_KEEP_GPU_DEPTH` and `EDEN_NX2_TC_GPU_DROP_WRITEBACK`: the title menu shows the moon. |
| `0400486024DEC000` | The Legend of Zelda: Ocarina of Time | #120 | Keeps a GPU-written depth image out of the aggressive drop: the map shadows stay after the map closes. |
| `0400C3F00006E000` | Mario Kart World (Switch 2) | #153, #173, #178 | Memory profile, mesh fallback and the switches that the crash and FPS runs changed. |
| `010065D018172000` | Moving Out 2 | #190 | Texture flicker A/B: four texture switches off. Not yet confirmed; see the file. |
| `0100C4C00E73E000` | Moving Out | #190 | Same texture flicker A/B as Moving Out 2: four texture switches off. Not yet confirmed. |

A file without a line for a switch keeps the `env.txt` value of that switch.

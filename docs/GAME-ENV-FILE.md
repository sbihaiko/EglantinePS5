# Per-game switch file

A game can have its own switch values. Its file sets them for that game only. The other games keep the values of `env.txt`.

The feature is off by default. Turn it on in `env.txt` with `EDEN_ENV_GAME_FILE=1`. The app reads that switch once, at start.

## The file

Path: `/data/eglantineps5/config/games/<TITLE_ID>.env`

`<TITLE_ID>` is the game's title ID: 16 upper-case hex digits. Ocarina of Time is `0400486024DEC000`.

The format matches `env.txt`: one `NAME=VALUE` line for each switch. A line that starts with `#` is a comment. Empty lines apply nothing. Edit the file over FTP. The app has no screen for it.

## What the app does

1. At the launch of a game, before its core loads, the app reads the file for that title ID, if the file exists.
2. The app sets each entry over the `env.txt` value of that switch.
3. The app logs one line for each applied entry: `EDEN_ENV_GAME <TITLE_ID> NAME=VALUE`.
4. When the session ends, the app restores each switch. A switch that `env.txt` set gets its `env.txt` value back. A switch that `env.txt` did not set is unset.

## Switches read once per process

Some switches are read once, when the app starts, and not again for each game. A game's file cannot change them. The app skips such an entry and logs it once:

`EDEN_ENV_GAME <TITLE_ID> NAME ignored: read at app start`

The list of these switches is `kReadOnceAtStart` in `headless/game_env_file.h`.

## Recommended files

The repository keeps one file for each game under `docs/game-config/` (see its README).

## Examples

To the Moon, with the texture-cache switch off for the check in [#150](https://github.com/sbihaiko/EglantinePS5/issues/150). Replace `<TITLE_ID>` with the title ID of the game:

`games/<TITLE_ID>.env`

```
# To the Moon: texture-cache write-back off (#150)
EDEN_NX2_TC_GPU_DROP_WRITEBACK=0
```

Ocarina of Time, with the depth switch on for the map shadows in [#120](https://github.com/sbihaiko/EglantinePS5/issues/120):

`games/0400486024DEC000.env`

```
EDEN_NX2_TC_KEEP_GPU_DEPTH=1
```

DBZ, with the guest clock recovery on. The app reads this switch at each launch:

`games/<TITLE_ID>.env`

```
# DBZ: guest clock recovery on
EDEN_GUEST_CLOCK_RECOVER=1
```

A game with the guest clock off. The guest tick counter then follows the clock. The app reads this switch at each launch:

`games/<TITLE_ID>.env`

```
# Guest clock off
EDEN_GUEST_CLOCK=0
```

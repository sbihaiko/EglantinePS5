# Shortcut app fade to black (spike for spec #201, issue #225)

The home-screen shortcut is a forwarder tile. It starts the main app (`PPSA98515`) with the
forwarded game's arguments. This spike finds out on the console whether the shortcut app draws a
frame of its own before it starts the main app, and how long passes from the shortcut press to the
main app's first frame. The answer decides ticket 9 of spec #201.

**Current status.** The startup frame trace and its host check exist. The RED commit,
"headless: test the startup frame trace switch and lines (RED)", comes before the header commit.
A syntax-only compile of the check fails there, because the header is missing. The header commit
makes that compile pass. The host check has not run on a Linux build host, so no run result is
recorded here. The spike procedure and the result template are below. No console session has run
this procedure yet, so every result field is `not yet measured`. The console run belongs to the
owner: the owner hands this procedure to the console proxy Astra. The evidence must name the
console firmware and the build. A comment on spec #201 must record the result and the decision for
ticket 9. That comment is pending the owner.

## What the repository holds

- The shortcut app (forwarder) source is not in this repository. `headless/forwarder_tile.cpp`
  builds a tile from the prebuilt template in `headless/forwarder/template/`. The template holds
  `eboot.bin` and `sce_module/libc.prx` from heydemoura/ps5-forwarder-format at commit
  `22e8762` (GPL-3.0). Strings in `eboot.bin` name the launcher messages
  (`forwarder launcher %s starting (pid %d), listening on 127.0.0.1:%d`,
  `sceSystemServiceLaunchApp(%s) structsize=%u rc=0x%08X`), the log path
  `/data/forwarder-manager/launcher.log`, and `libSceVideoOut.sprx`. The strings alone do not
  show whether the shortcut app draws or fades a frame. Only the console run answers that.
- The main app logs its build and firmware in the boot trace (`headless/boot_trace.h`). It logs
  `EDEN_STAGE backend=<backend> phase=<name> mono_ns=<ns>` lines with the absolute steady clock
  value. It logs `EDEN_STAGE backend=<backend> phase=first_frame_callback mono_ns=<ns>` on the
  first frame callback (`headless/graphics.cpp`, `GraphicsWindow::OnFrameDisplayed`). It logs
  `EDEN_LOADING frame=<n> scene=<0|1>` for the first loading frames and
  `EDEN_LOADING_DONE frames=<n> seconds=<s>` when the game becomes visible.
- Those existing lines do not give the time of the main app's first presented frame relative to
  process start. `EDEN_STAGE` carries only the absolute `mono_ns` value. `EDEN_LOADING` carries
  no time. The boot trace carries `+<n>ms` lines, but it has no first-present line. OpenGL also
  calls the frame callback while the loading screen still holds the frame. The new trace adds
  the missing timestamp and does not change any existing line's fields or order.

## Switch

| Switch | Read once at start | Default | Values |
|---|---|---|---|
| `EDEN_STARTUP_FRAME_TRACE` | yes | unset (off) | unset, empty or `0`: off; any other value: on |
| `EDEN_ENV_NOTICE` | before env.txt | unset (off) | unset, empty or `0`: off; any other value: on; lists the env.txt files read |

The app reads the same env.txt files as always, in order: `/data/eglantineps5/config/env.txt`,
`/data/homebrew/PPSA98515/env.txt`, then `/data/eglantineps5/env.txt`. A later file wins. The
app reads `EDEN_STARTUP_FRAME_TRACE` once, after env.txt applies. A per-game switch file cannot
change it (`headless/game_env_file.h` lists it as read once at start). With the switch off, the
app writes no `EDEN_STARTUP_FRAME` line and behaves as before.

## Log lines to read

`EDEN_STARTUP_FRAME` goes to standard output. The repository does not name the file that receives
standard output. On the console, confirm that the line lands in `/data/eglantineps5/logs/heap.log`.
It is flushed at once. The steady clock and `mono_ns` are the same time base as
`EDEN_STAGE`. `elapsed_ms` is whole milliseconds since `main` entry, captured before env.txt is
read.

| Line | Meaning |
|---|---|
| `EDEN_STARTUP_FRAME event=process_start mono_ns=<ns>` | Written once when the switch is read. `<ns>` is the time taken at `main` entry. |
| `EDEN_STARTUP_FRAME event=first_present backend=<Vulkan\|OpenGL> phase=<loading\|game> elapsed_ms=<ms> mono_ns=<ns>` | Written once, after the main app presents its first frame. `phase=loading` is the loading screen; `phase=game` means a game frame was presented before any loading frame. |
| `EDEN_STARTUP_FRAME event=first_game_frame backend=<Vulkan\|OpenGL> elapsed_ms=<ms> mono_ns=<ns>` | Written once, after the main app presents its first game frame. |

Other lines for the evidence:

| Line | Where | Meaning |
|---|---|---|
| `[EglantinePS5 diag] +<ms> diagnostic build <version> (<date time>), firmware sdk_version 0x<hex>, pid <pid>, uid <uid>/<euid>` | `/data/eglantineps5/logs/boot-trace.txt`, kernel log | Build, firmware `sdk_version`, process. |
| `[EglantinePS5 diag] +<ms> ...` | `boot-trace.txt`, kernel log | Early startup steps with milliseconds since the boot trace start: forwarded game, graphics window, loading the game, game loaded. |
| `EDEN_STAGE backend=<backend> phase=first_frame_callback mono_ns=<ns>` | `heap.log` | Existing first frame callback line. |
| `EDEN_LOADING frame=<n> scene=<0\|1>`, `EDEN_LOADING_DONE frames=<n> seconds=<s>`, `EDEN_GAME_VISIBLE guest_frames=<n> ...` | `heap.log` | Loading screen frames and transition to the game. |
| `EXEC /app0/eboot.bin ...` | kernel log (`tools/klog.py` adds the host time and elapsed seconds) | Main app process start. |
| `forwarder launcher ...`, `sceSystemServiceLaunchApp(...)`, `launch slot busy; ...`, `launch requested; waiting to be closed` | `/data/forwarder-manager/launcher.log` (path named in the template strings; confirm on the console) | Shortcut app launcher activity. |

## Console procedure

The console session belongs to the owner or to the console proxy Astra. Run the whole session
under one console lease (`CONSOLE_COORDINATION.md`):

```sh
python3 tools/console-lease.py --host 192.168.0.190 run --wait -- COMMAND
```

1. Build and install a package from the commit that holds this document. On the Linux build
   host, run `make package` or `make install PS5_HOST=<address>` (`docs/BUILDING.md`). Do not
   build on the Mac. Record the commit SHA as the build sha.
2. On the console, clear the app's old logs and set the switch in `/data/eglantineps5/env.txt`:
   add the line `EDEN_STARTUP_FRAME_TRACE=1`.
3. Start the kernel log capture before the press (`docs/CONSOLE-DEBUG-TOOLS.md`; klogsrv keeps
   no history):
   ```sh
   python3 tools/klog.py --out klog.txt --seconds 300 --quiet
   ```
4. Set up a camera or a capture card on the TV so that the press, the screen and the TV time are
   visible together. Record at the highest frame rate available. Write down the capture method
   and its frame rate.
5. Confirm which shortcut tile holds the forwarded game and which game file it uses. Note the
   shortcut title ID and the game file name.
6. Press the shortcut once. Let the main app reach its loading screen and then its game screen.
   If the app shows an error instead, keep the logs and record the error text.
7. Stop the capture and `klog.py`. Pull the logs from the console with FTP:
   - `/data/eglantineps5/logs/heap.log`
   - `/data/eglantineps5/logs/stderr.log`
   - `/data/eglantineps5/logs/boot-trace.txt`
   - `/data/forwarder-manager/launcher.log` (if the file exists)
   - `klog.txt` from the host.
8. Remove `EDEN_STARTUP_FRAME_TRACE=1` from `/data/eglantineps5/env.txt`, or set it to `0`, so
   the trace stays off for later sessions.
9. Read the evidence:
   - Answer "does the shortcut app draw a frame before the main app starts?" from the video: look
     at the frames between the press and the first frame of the main app. Check whether the
     shortcut app shows a frame of its own, and whether that frame changes before the main app
     appears. Cross-check the order in `klog.txt` (`EXEC /app0/eboot.bin`) and
     `/data/forwarder-manager/launcher.log`.
   - Measure the time from the shortcut press to the main app's first frame from the video
     timestamps. Record the press frame and the first main-app frame. State the method and the
     capture rate beside the value.
   - As a second measurement with the app's own clock, record the `EDEN_STARTUP_FRAME` lines from
     `heap.log`. `event=first_present ... elapsed_ms=<ms>` is the time from `main` entry to the
     first presented frame. Add the host time of `EXEC /app0/eboot.bin` in `klog.txt` to place it
     beside the press. Do not mix the two clocks into one value without naming both sources.
   - Record the firmware from the `[EglantinePS5 diag] ... firmware sdk_version 0x<hex>` line and
     from the console settings.
10. Fill the result template below. Record the result and the decision for ticket 9 in one
    comment on spec #201, and link that comment from issue #225. Do not record a value that the
    evidence does not show.

## Result template

Every field starts as `not yet measured`. Replace a value only with evidence from the console
run, and name the evidence file or capture beside it.

| Result field | Value |
|---|---|
| Shortcut app draws a frame before the main app starts (yes/no) | not yet measured |
| Time from shortcut press to the main app's first frame | not yet measured |
| Console firmware (`sdk_version`) | not yet measured |
| Build sha | not yet measured |
| Decision for ticket 9 | not yet measured |

Supporting evidence:

| Evidence field | Value |
|---|---|
| Shortcut title ID and game file | not yet measured |
| Capture method and frame rate | not yet measured |
| Video press timestamp and first main-app frame timestamp | not yet measured |
| Boot trace diagnostic build and firmware line | not yet measured |
| `EDEN_STARTUP_FRAME event=process_start` line | not yet measured |
| `EDEN_STARTUP_FRAME event=first_present` line | not yet measured |
| `EDEN_STARTUP_FRAME event=first_game_frame` line | not yet measured |
| `EDEN_STAGE ... first_frame_callback` line | not yet measured |
| `EDEN_LOADING` and `EDEN_LOADING_DONE` lines | not yet measured |
| Boot trace steps from forwarded game to graphics window and load | not yet measured |
| `EXEC /app0/eboot.bin` host time in `klog.txt` | not yet measured |
| `/data/forwarder-manager/launcher.log` lines, or "file absent" | not yet measured |
| Observations from the captured video (frames between press and main app) | not yet measured |

Decision rule for ticket 9, applied after the evidence exists:

- If the shortcut app draws a frame of its own before it starts the main app, then ticket 9 can
  use the shortcut app to fade its own art to black. Record the measured press-to-main-app time
  as the handoff budget.
- If the shortcut app draws no frame of its own, then the fade from the shortcut art cannot run
  in the shortcut app. Record that finding for the owner and for ticket 9 before any transition
  ticket uses a shortcut-side fade.

## Acceptance criteria and status

| Criterion | Status |
|---|---|
| 1. Records whether the shortcut app draws a frame before the main app starts | Open; not yet measured (console run belongs to the owner) |
| 2. Records the time from the shortcut press to the main app's first frame | Open; not yet measured (console run belongs to the owner) |
| 3. Evidence names the console firmware and the build | Open; the procedure and the log fields exist; values not yet measured |
| 4. Spec comment records the result and the decision for ticket 9 | Open; not yet measured |

## Verification

`headless/startup_frame_trace.h` holds the switch, the once-only state and the line format.
`headless/startup_frame_trace_check.cpp` is the host check. `tools/build-headless-host.sh` builds
and runs it as `eden-startup-frame-trace-check` on the Linux build host. The release workflow
does not run this check. Its lightweight checks compile `headless/env_file_check.cpp` directly,
and that check asserts that `EDEN_STARTUP_FRAME_TRACE` is read once at start.

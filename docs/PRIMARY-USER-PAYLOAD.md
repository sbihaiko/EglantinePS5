# Primary-user probe payload (spec #195, issue #228)

The primary-user probe runs as a resident payload. The spike #205 probe ran inside the app and
read no Home user switch on firmware 11.20. A payload runs outside the app, so it reads the same
candidate signals from another process.

## Start and stop

1. Start `/data/homebrew/PPSA98515/primary-user-probe.elf` through Ariel `exec`. The payload is an
   ordinary ELF; do not use the payload loader (`hbldr`).
2. The payload has no switch. It runs until it receives a `TERM` signal, for example
   `kill <pid> TERM`.
3. The payload exits with code `0` after `TERM`. It writes an `EDEN_PRIMARY_USER_STOP` line first.

## Log

The payload appends to `/data/eglantineps5/primary-user-probe.log`. It writes no other file.

| Line | Source | Content |
|---|---|---|
| `EDEN_PRIMARY_USER_PROBE state=on poll_ms=250 agree=3` | `primary_user_probe.h` | Start marker. |
| `EDEN_PRIMARY_USER_SAMPLE ...` | `primary_user_probe.h` | One sample of the #205 candidates every 250 ms. |
| `EDEN_PRIMARY_USER_EVENT ...` | `primary_user_probe.h` | One login or logout event from `sceUserServiceGetEvent`. |
| `EDEN_PRIMARY_USER_DEBOUNCE ...` | `primary_user_probe.h` | An accepted user, or an invalid or ambiguous reading. |
| `EDEN_PRIMARY_USER_PAYLOAD t_ms=... login_rc=... login=...` | `primary_user_probe_payload.h` | The raw login user ids, read with no pad filter. |
| `EDEN_PRIMARY_USER_STOP t_ms=...` | `primary_user_probe_payload.h` | Written once on `TERM`. |

`t_ms` counts milliseconds from the payload start. The `EDEN_PRIMARY_USER_SAMPLE` line keeps the
#205 field order. The debounce rule is the #205 rule: three identical valid samples accept a user.

## Open part

The shell process user (SceShellUI or SceShellCore) is not read yet. No SDK call for it is checked
in this tree. The payload does not log this candidate.

## Build and host check

The release workflow builds the payload with `tools/package-headless-native.sh`, using the pinned
PS5 Payload SDK v0.42. The host check runs on a Mac with the host compiler, not with `make`:

```sh
/usr/bin/c++ -std=c++20 -UNDEBUG -Wall -Wextra -Werror -Iheadless \
    -o .scratch/primary-user-payload-check headless/primary_user_payload_check.cpp
.scratch/primary-user-payload-check
```

The check pins the payload line, the stop line and the parser of the #205 sample, and it replays a
mixed log through the #205 debounce rule.

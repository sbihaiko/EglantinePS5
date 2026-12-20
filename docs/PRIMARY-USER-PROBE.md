# Primary Home/UI user signal probe (spike 3 of spec #195, issue #205)

The probe samples every candidate signal for the primary Home/UI user on firmware 11.20. It logs
each sample with a timestamp, the login and logout events that the SDK exposes, and the result of
the three-sample debounce rule. The probe is off by default and sits behind its own switch.

**Current status.** The probe source, the host check and the evidence template exist. The host
check passes. No console session has run the probe yet. Every acceptance criterion that needs a
real console transition remains open (criteria 1 to 7 of issue #205). The owner runs the console
steps below and records the evidence in a comment on spec #195.

## Switch

| Switch | Read once at start | Default | Values |
|---|---|---|---|
| `EDEN_PRIMARY_USER_PROBE` | yes | unset (off) | unset, empty or `0`: off; any other value: on |

The app applies the `env.txt` files first, as `EDEN_ENV_GAME_FILE` describes, and reads the switch
once after that, before it starts the launcher. The switch is in `kReadOnceAtStart` in
`headless/game_env_file.h`, so a game's own switch file cannot change it for one launch. When the
switch is off, the probe starts no thread and logs nothing.

## Candidate signals

The probe samples these candidates in every sample.

| Signal | Source | Valid reading |
|---|---|---|
| `home` | `sceUserServiceGetCurrentUserGroupIndex` and `/system_data/priv/home/user_list.dat` offset `0x44` give the current group (`home_group` and `home_file_group`). The file `/system_data/priv/home/user_list.dat.<group>` holds up to 16 int32 user ids (`home_users`). `sceUserServiceGetRegisteredHomeUserIdList` gives `home_registered` as a diagnostic. | `home_users` names exactly one distinct non-negative user id. |
| `foreground` | `sceUserServiceGetForegroundUser` | The return code is `0` and the user id is not negative. |
| `launcher` | `sceUserServiceGetInitialUser` (the user that launched the app) | The return code is `0` and the user id is not negative. |
| `controller` | For each user in `sceUserServiceGetLoginUserIdList`, `scePadGetHandle(user, 0, 0)` finds a bound controller. | Exactly one distinct non-negative user is bound. Diagnostic only. |
| `octet` | `/data/octet/owner` and `/data/octet/owner.1`, `.2`, `.3` hold a hex user id, for example `10000000`. `0` and `ffffffff` mean none. | Exactly one distinct non-negative user is bound. Diagnostic only. |

Spec #195 makes the controller and octet bindings diagnostic only. They do not gate the primary
user. A signal with no user, or with two different users, is invalid and ambiguous.

## Poll, events and the debounce rule

1. The probe takes a sample every 250 ms. The first sample is at `t_ms=0`.
2. The probe polls `sceUserServiceGetEvent` every 20 ms. A login (type `0`) and a logout (type
   `1`) each log an `EDEN_PRIMARY_USER_EVENT` line and take an immediate sample with
   `trigger=event`.
3. The debounce rule reads every sample, poll or event-triggered. Three consecutive valid samples
   with the same user accept that user for the signal. The third sample logs
   `EDEN_PRIMARY_USER_DEBOUNCE state=accepted user=<id> agree=3`.
4. An invalid or ambiguous sample logs `state=invalid user=-1 agree=0` once, resets the streak and
   suspends accepting new users. The signal accepts a user again only after three consecutive
   valid samples agree.

The debounce rule and the log parsers are in `headless/primary_user_probe.h`. The console sampler
is in `headless/primary_user_probe_runtime.cpp`.

## Log lines

The probe writes these lines to Eden's Input log (`/data/eglantineps5/user/log/eden_log.txt`). The
field order is fixed. No existing log line or field is renamed, removed or reordered, and the swap
store format is unchanged.

```text
EDEN_PRIMARY_USER_PROBE state=on poll_ms=250 agree=3
EDEN_PRIMARY_USER_SAMPLE t_ms=0 trigger=poll home_group=0 home_group_rc=0x0 home_file_group=0 home_users=268435456 home_registered=268435456,268435457 home_registered_rc=0x0 foreground=268435456 foreground_rc=0x0 launcher=268435456 launcher_rc=0x0 controllers=268435456 octet=268435456,-1,-1,-1 event_rc=0x80960007
EDEN_PRIMARY_USER_EVENT t_ms=600 type=0 event=login user=268435457
EDEN_PRIMARY_USER_DEBOUNCE t_ms=1100 signal=home state=accepted user=268435456 agree=3
```

- `trigger` is `poll` or `event`.
- `home_users`, `home_registered` and `controllers` are comma-separated decimal ids. `-` means an
  empty list.
- `octet` holds four comma-separated decimal ids or `-1` for an empty slot.
- `event_rc` is the last `sceUserServiceGetEvent` return code. `0x80960007` means no event and
  `0x80960002` means the user service was not initialized yet.
- `type=0 event=login` and `type=1 event=logout` name the two event types the SDK exposes.
  Another type logs `event=other`.

## Host check and log replay

`headless/primary_user_probe_check.cpp` tests the switch, the fixed log format, the parsers, the
Home/UI and octet files, the candidate validity rules and the debounce rule with `assert()`. The
check runs as `eden-primary-user-probe-check` in `tools/build-headless-host.sh`.

To replay a pulled log on the host:

```sh
${CXX:-c++} -std=c++20 -O1 -UNDEBUG -o .local/primary-user-probe-check headless/primary_user_probe_check.cpp
./.local/primary-user-probe-check eden_log.txt
```

The replay prints every `EDEN_PRIMARY_USER_EVENT` and `EDEN_PRIMARY_USER_DEBOUNCE` line that the
log's samples produce, followed by `samples=<n> events=<n> debounce=<n>`. The replay uses the
same parsers and debounce rule as the console probe.

## Owner steps on the console

1. Build and deploy the release files from this commit.
2. Add `EDEN_PRIMARY_USER_PROBE=1` to `/data/eglantineps5/env.txt`.
3. Start EglantinePS5. Check that `EDEN_PRIMARY_USER_PROBE state=on poll_ms=250 agree=3` is in
   `/data/eglantineps5/user/log/eden_log.txt`.
4. Run the eight cases of the evidence template below on the console. Record the clock time of
   each transition.
5. Copy `/data/eglantineps5/user/log/eden_log.txt` to the host before the app restarts. A restart
   starts a new log.
6. Run the replay command above on the copied log. Keep the `EDEN_PRIMARY_USER_*` lines and the
   replay output with the evidence.
7. Set `EDEN_PRIMARY_USER_PROBE=0` or remove the line from `env.txt` after the run.
8. Post the filled template on spec #195. Do not commit a log that holds personal data.

## Evidence template (firmware 11.20)

Fill one block for each of these eight cases:

| Case | Transition | Active controllers |
|---|---|---|
| 1 | Sign-in | One |
| 2 | Sign-in | Two |
| 3 | Sign-out | One |
| 4 | Sign-out | Two |
| 5 | Controller swap | One |
| 6 | Controller swap | Two |
| 7 | Application-to-Home | One |
| 8 | Application-to-Home | Two |

Use one block per case:

```text
Case: <1 to 8>
Transition: <sign-in / sign-out / controller swap / application-to-Home>
Active controllers before -> after: <one or two; controller ids if known>
Home/UI user before -> after: <user id, or none>
Console clock time of the transition: <hh:mm:ss>
SDK events:
  EDEN_PRIMARY_USER_EVENT ...
  (write "none exposed" when the SDK logs no event for the transition)
Immediate resample after the event:
  EDEN_PRIMARY_USER_SAMPLE ... trigger=event ...
Samples for the three agreeing samples (t_ms):
  home: <t1>, <t2>, <t3>
  foreground: <t1>, <t2>, <t3>
  launcher: <t1>, <t2>, <t3>
  controller: <t1>, <t2>, <t3>
  octet: <t1>, <t2>, <t3>
Debounce result per signal:
  EDEN_PRIMARY_USER_DEBOUNCE ...
Signal that names the current Home/UI user in this case: <home / foreground / launcher / none>
Notes (exposed event types, invalid/ambiguous samples, suspended time): <text>
```

The evidence is complete when, for every case, one signal names the current Home/UI user, the
sample timestamps show when the probe sampled it, and the debounce result shows when three
identical valid samples accepted it. Record an invalid or ambiguous reading when one occurs.

## Acceptance criteria still open

| Criterion | State |
|---|---|
| 1. The probe samples every candidate signal with timestamps | Source and host check done; console evidence open |
| 2. Evidence covers sign-in, sign-out, controller swap and application-to-Home | Open; needs the owner's console session |
| 3. Evidence covers one active controller and two active controllers | Open; needs the owner's console session |
| 4. One signal names the current Home/UI user in every tested case | Open; needs the console evidence |
| 5. Evidence records the debounce result for a 250 ms poll and three identical samples | Rule and log parsing tested on the host; console evidence open |
| 6. Evidence states which login and logout events the SDK exposes | Probe logs exposed events; console evidence open |
| 7. A spec comment records the chosen signal and the debounce rule | Open; follows the console evidence |

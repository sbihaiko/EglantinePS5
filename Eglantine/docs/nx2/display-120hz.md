# NX2 display 120 Hz capability

Switch: `EDEN_NX2_DISPLAY_120=1`. The nx2:vi2 session reads it when it starts. Unset, or any other value, keeps today's behavior. The switch is off by default.

Ported from `zortos293/Lichii` commit `e485163bb3` (branch `nx2`, PR 3595), functions `SetDisplayModeCapability`, `QueryDisplayRefreshRate`, `UpdateDisplayRefreshRate`, `Nx2DisplayRefreshRateHz`, `BindChange`, `UnbindNativeEvent` and `BindVsync`.

## Behavior with the switch on

- Command 301 (`SetDisplayModeCapability`) sets the display mode capability bits of the default display. Bit 1 is the 120 Hz capability.
- Command 103 (`QueryDisplayRefreshRate`) replies with the active refresh rate in Hz.
- The active rate is 120 Hz when the capability is set and no limit below 120 Hz applies. The limits are the FPS limit, the host frame rate cap, and the configured vsync rate. Otherwise it is 60 Hz.
- An online-locked session stays at 60 Hz.
- Command 263 (`BindDisplayRefreshRateEvent`) marks its slot. A change of the active rate signals the marked slots.
- Commands 261 (`BindDisplayVsyncEvent`) and the unbind commands (262 to 272, even) clear the slot's refresh-rate mark.

## Behavior with the switch off

Command 301 stays a stub and replies as before. Command 103 replies 60.

## Not ported

- The vsync event rate and the present pacing floor from `e485163bb3` (`Nx2EffectiveVsyncRateHz`, `Nx2PacedVblankInterval`). They change frame pacing, which this slice does not measure.
- Mode-bit reply encoding. Upstream replies 1 for 60 Hz and 2 for 120 Hz. This port replies the rate in Hz, as the comment on `QueryDisplayRefreshRate` documents. The SDK reading is not verified.

## Performance

No speed gain is claimed. The keep or drop decision waits for the baseline in #262 (measured in #267).

## Tests

`NX2 display refresh rate follows 120 Hz capability and caps` in `Eglantine/src/tests/video_core/nx2_display_refresh_rate.cpp`. The `video_core_tests` target runs it in the release workflow's `host-tests` job.

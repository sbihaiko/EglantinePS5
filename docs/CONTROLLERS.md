# Controllers on this console

This page lists every controller used on the console. For each one it gives
the path the input takes, the console user, and how to pair, switch off, and
sign out. The button maps of the USB pads are in the octet
[controller map](https://github.com/sbihaiko/octet/blob/main/docs/CONTROLLER-MAP.md).
The Bluetooth bridge's own changes are in the AnyPad fork
[README](https://github.com/sbihaiko/any-pad#this-fork-what-differs-from-the-parent-project).

## Paths

A controller reaches the console by one of four paths. Every path except
PoorDS4 ends in a virtual DualSense, which every app and game reads.

| Path | Payload | Link | Repository |
|---|---|---|---|
| Native | none (system) | Bluetooth or USB cable | — |
| octet | `octet.elf` | USB dongle or cable | `sbihaiko/octet` (fork of `sub0x00001/octet`) |
| AnyPad | `AnyPad-PS5-<version>.elf`, 0.9.21 or later | Bluetooth, TP-Link UB500 USB adapter | `sbihaiko/any-pad` (fork of `elmonomalvad0/any-pad`) |
| PoorDS4 | `PoorDS4.elf` | Bluetooth (DualShock 4 only) | `ItsBlurf/PoorDS4` |

octet, AnyPad and PoorDS4 start from `/mnt/usb0/ps5_autoloader/autoload.txt`
after the jailbreak runs. A console restart needs the jailbreak again before
any of them runs.

## Bluetooth adapter for AnyPad

AnyPad uses a TP-Link UB500 (`2357:0604`, Realtek RTL8761BU). AnyPad finds it
by its USB id, so any port works. The DualSense and the DualShock 4 stay on
the console's own Bluetooth chip.

**Keep the adapter away from USB 3 drives.** With the UB500 next to the USB
drives, the Xbox controller link delivered 0 to 4 packets per second and the
pad lost button presses. After the owner moved the dongle, the same pad
delivered 49 to 87 reports per second. The SN30 Pro sent 66 to 68 reports per
second in both positions. If an AnyPad pad loses input, move the dongle
first.

**Do not run AnyPad 0.9.20 or older.** Those versions read the console's own
chip. The DualSense and the DualShock 4 then stop connecting until the console
restarts.

- **Firmware:** `rtl8761bu_fw.bin` and `rtl8761bu_config.bin` must be in
  `/data/anypad/firmware/`. AnyPad loads them into the adapter each time the
  adapter gets power. On 1 January 2027 the firmware is `0xddd5c761` (from the
  Windows driver 1.9.1038.3023, BT 5.4). The older files stay in the same
  folder: `rtl8761bu_fw.bin.dfc6d922` (linux-firmware, reported bad for Xbox)
  and `rtl8761bu_fw.bin.09a98a6b` (the Xbox pad called AnyPad and the
  connection did not complete in 20 s).
- **No adapter:** AnyPad shows the reason on its page and waits for **Retry**.
- **New version:** copy the ELF to `/mnt/usb0/ps5_autoloader/` and change its
  name in `autoload.txt`.
- **Pairings:** a pad paired on the console's own chip must be paired once more
  on the adapter.

Tested on 21 December 2026 with AnyPad 0.9.21 to 0.9.23: the DualSense and the
DualShock 4 reconnect while AnyPad runs. The start from the autoload after a
console restart is not tested yet.

## Controller list

| Controller | Path | Mode or identity | Console user |
|---|---|---|---|
| DualSense | Native | — | the person who picks it |
| Atari CX Wireless, yellow | octet | `0e6a:4011`, USB port `…,3` | `Atari-1` |
| Atari CX Wireless, pink | octet | `0e6a:4011`, USB port `…,2` | `Atari-2` |
| Hyperkin Trooper V2 | octet | `2e24:386a` | `Atari-USBC` |
| NES-style pad (Nitendinho) | octet | `0f0d:00c1`, name `Pro Controller` | `Nitendinho` |
| Master System pad | octet | `0f0d:00c1`, name `Pro?Controller` | `MasterSystem` |
| 8BitDo M30, black | octet | XInput `045e:028e`, USB port `1,1,2` | `SegaGenesis` |
| 8BitDo M30, white | octet | XInput `045e:028e`, USB port `1,1,1` | `SegaSaturn` |
| 8BitDo Ultimate 2C | octet | XInput `2dc8:310a` | the user on the screen when it connects |
| 8BitDo Pro 3 (receiver) | octet | DInput `2dc8:3109` | the user on the screen when it connects |
| Xbox Wireless Controller | AnyPad | `045e:02e0`, Bluetooth `98:7A:14:6B:DB:C6` | the user on the screen when it connects |
| 8BitDo SN30 Pro | AnyPad | Android mode `2dc8:6101`, Bluetooth `E4:17:D8:64:58:25` | the user on the screen when it connects |
| 8BitDo 64 | AnyPad | D mode `2dc8:3019`, Bluetooth LE `E4:17:D8:97:43:3D` | the user on the screen when it connects |
| DualShock 4 | PoorDS4 | — | the user who opens the game |

octet signs in the named user of a pad (`Atari-1` and the others) when the pad
connects. The console user of any pad can change later: choose another user for
the pad on the console. octet and AnyPad both follow that change.

## Pairing

- **octet pads:** plug the dongle into the USB hub. There is no pairing on the
  console.
- **AnyPad pads:** open the AnyPad page (port 8095) and tap **Pair**. Then put
  the pad in pairing mode. AnyPad keeps the pairing in `/data/anypad/pads.db`
  (`keep_pairs=1`), so a paired pad reconnects by itself after AnyPad or the
  console restarts.
  - **Xbox:** hold the pairing button on top until the Xbox button blinks fast.
  - **8BitDo SN30 Pro:** use Android mode. Switch it on with **B + Start**,
    then hold **Select** 3 s until the LEDs blink fast. Each mode has its own
    Bluetooth address:

    | Mode | Switch on with | Identity | Address | Result |
    |---|---|---|---|---|
    | Android | **B + Start** | `2dc8:6101`, generic HID | `E4:17:D8:64:58:25` | works; reconnects by itself |
    | Switch | **Y + Start** | `057e:2009` | `E4:17:D8:64:3C:7D` | pairs, but freezes when it reconnects by itself |
    | DualShock 4 | — | `054c:05c4` | `E4:17:D8:64:C3:BE` | the system connects it natively; AnyPad cannot pair it (status `0x0b`) |

    To switch it off, hold **Start** 3 s.
  - **8BitDo 64:** set the switch to **D** and press **Start**. Then hold the
    pair button on top 3 s until the LEDs blink fast. The **S** position
    (Switch mode) is not tested.
- **DualSense:** native. If it blinks and does not connect, also on a USB cable,
  restart the console.

## SN30 Pro button map and sticks

AnyPad reads the SN30 Pro in Android mode as a generic HID pad. Two files on
the console change its default behaviour.

The button map is `/data/anypad/maps/2DC8_6101.map`:

```
button1=circle
button2=cross
button4=triangle
button5=square
button11=touchpad
```

| SN30 Pro button | Sends |
|---|---|
| A (right) | circle |
| B (bottom) | cross |
| X (top) | triangle |
| Y (left) | square |
| Select | touchpad |

The pad has no button left for **Create**, so screen capture from the pad is
not available.

The stick curve is a line in `/data/anypad/settings.txt`:

```
stick_curve E4:17:D8:64:58:25 50
```

The SN30 Pro on firmware 2.07, the latest, sends the full stick value at about
half the physical travel. AnyPad cannot recover the rest. The curve (`0`
straight to `100` square) gives finer control near the centre and keeps the
full value where the pad reaches it.

Both files apply when the pad connects. To apply a change, restart AnyPad
(`POST /api/stop`, then start the ELF again). The pad reconnects by itself.
Do not switch the pad off for this: it makes the pad leave. With
`logout_on_pad_off=1` that also signs out its user.

## 8BitDo 64 button map

AnyPad reads the 8BitDo 64 in D mode as a generic HID pad, with the default
map. It needs no map file.

| 8BitDo 64 control | Sends |
|---|---|
| Stick | left stick |
| C buttons | right stick |
| D-pad | D-pad |
| A | cross |
| B | circle |
| L, R and the two Z buttons | L1, R1, L2 and R2 (which button sends which is not checked) |
| Start | Options |
| Two of the small top buttons | PS and Create |

The pad has no **square** and no **triangle**.

## Switching a pad off and signing out

A pad that leaves signs out the user who uses it at that moment, not the user
it was first bound to. This is true for octet and AnyPad.

| Controller | How to switch it off | How to switch it on again |
|---|---|---|
| Atari CX (one button) | hold fire 10 s, outside the emulator | press fire |
| Other octet pads | hold the button that sends PS 10 s (**Start** on the Nitendinho and the Master System pad) | press the same button |
| AnyPad pads | switch the pad off; the console sees the link drop after the Bluetooth timeout (up to about 75 s) | switch the pad on |
| DualSense | hold PS about 10 s | press PS |

An Xbox controller cannot be switched off over Bluetooth. After a disconnect
it blinks until its own timeout.

Stopping AnyPad or octet does not sign anybody out.

## Settings and logs

| Item | Path |
|---|---|
| AnyPad settings | `/data/anypad/settings.txt` (`logout_on_pad_off=0` since 1 January 2027; `disconnect_on_logout`, `keep_pairs=1`) |
| AnyPad adapter firmware | `/data/anypad/firmware/` |
| AnyPad paired pads | `/data/anypad/pads.db` |
| AnyPad button maps | `/data/anypad/maps/VVVV_PPPP.map` |
| AnyPad log | `/data/anypad/anypad.log` |
| AnyPad page | `http://<console>:8095` |
| octet log | `/data/octet/octet.log` |
| octet page | `http://<console>:8090` |
| octet slot owners | `/data/octet/owner` |
| PoorDS4 status | `/data/poords4/game-pad-bridge-supervisor.txt` |

Log lines to look for:

- `slot N: device … now used by user …` — the console gave the pad to another user.
- `slot N: pad left, logout user …` — AnyPad signed out the pad's current user.
- `slot N: pad off by …` — octet switched a pad off from the pad.
- `a Bluetooth adapter` — AnyPad found the UB500.
- `rtl: firmware … loaded` — the adapter has its firmware.
- `Bluetooth ready` — AnyPad can take pads.

## AnyPad and the shared Bluetooth chip

AnyPad 0.9.20 and older use the console's own Bluetooth chip. While such a
version runs, the console's own Bluetooth pads (DualSense, DualShock 4) stop
connecting, and a console restart is the only fix. AnyPad 0.9.21 and later use
the USB adapter only and do not have this problem.

Test on firmware 11.20: AnyPad 0.9.20 ran 60 s with every write to the chip
off (`hci_mask=0`, `hci_ssp=0`, `hci_scan=0`, `hci_le=0` in
`/data/anypad/settings.txt`). Reading alone did the damage.

- AnyPad keeps USB reads open on the chip's function 0. Each USB packet goes to
  one reader only. In 60 s AnyPad read and dropped 3049 ACL packets of the
  system's link (handle 4) and a Sony pad's connection request.
- After AnyPad stopped, a DualShock 4 did not reconnect until a console restart.

No setting or code change in AnyPad fixes the shared chip. For this reason
AnyPad uses a dedicated USB adapter (see Bluetooth adapter for AnyPad).

### The system's Bluetooth devices

- `/dev/bt` takes management ioctls only: inquiry, connect and disconnect of
  paired pads, PIN reply. It carries no raw HCI or ACL packets.
- `/dev/bluetooth_hid` and `libSceBluetoothHid` work at the HID report level:
  register a device, read and write reports. They do not pair or control a link.
- The console has no Bluetooth socket family: `socket(AF_BLUETOOTH, ...)` gives
  `EAFNOSUPPORT`.
- `/dev/bt` and `/dev/hid` have mode `666`; `/dev/bluetooth_hid` and `/dev/mbus`
  have mode `600`.
- The kernel refuses `kern.proc.filedesc` ("not approved", PPRBUG-6864).
  `kern.proc.vmmap` works but gives no library paths. A payload cannot list who
  opens `/dev/bt`.

### Other payloads that use an external adapter

HearBridge-PS5 (Realtek RTL8761BU or CSR8510), BlueV (CSR 4.0, `0a12:0001`;
Realtek needs `rtl8761bu_fw.bin`) and BlueBird (RTL8761B, TP-Link UB500, or CSR
4.0) also leave the internal chip to the DualSense. AnyPad supports only the
UB500 with id `2357:0604`.

## Known problems

- **AnyPad pad loses input.** The controller is connected, but buttons skip or
  stop answering. Check that the UB500 is away from the USB 3 drives. On 1
  January 2027 the Xbox pad sent 0 to 4 packets per second next to the drives
  and 49 to 87 per second after the owner moved the dongle. With the adapter
  in the old position, the pad state stayed on the last value for 3 to 5 s.
  The link policy and the adapter firmware did not cause this problem.

- **DualSense or DualShock 4 does not connect after AnyPad 0.9.20 or older
  ran.** That version read the packets of the console's own Bluetooth chip.
  Restart the console, and use 0.9.21 or later with the adapter.
- **Pad tied to the system.** A pad that the system already connected answers
  AnyPad's call with `0x0b`. From AnyPad 0.9.14 the search leaves such a pad
  alone until the next search.
- **SN30 Pro freezes in Switch mode.** After it reconnects by itself, it sends
  one report and then nothing. Pairing it again makes it work until the next
  reconnect. Android mode does not have this problem.

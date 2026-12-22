# How app paths follow the USB drives

The console gives each USB drive a mount number, `/mnt/usb0` to `/mnt/usb7`. The
number can change at each boot. An app that stores `/mnt/usb1/...` then loses its
files. Three small payloads correct the stored paths at boot.

The state is that of 2026-12-22. The sources are in the Ariel repository, in
`bundles/storage_map`, `bundles/retro_links`, and `bundles/eden_links`.

## Why there are no symbolic links

A symbolic link with a fixed name would be the usual answer. This console does not
support it:

| Call | Result |
|---|---|
| `symlink()`, `symlinkat()` | `EOPNOTSUPP` |
| `readlinkat()` | `ENOSYS` |
| `nullfs` mount | `EOPNOTSUPP` |

The payloads rewrite the paths inside the configuration files instead. This page
calls such a path a "link", but it is plain text in a file.

## Boot order

`autoload.txt` runs these payloads in this order:

1. `shadowmountplus-1.7beta11.elf` makes `/mnt/usb0` to `/mnt/usb7` visible to each app.
2. `storage_map.elf` finds the drives that moved, by size.
3. `eden_links.elf` checks the ProsperoEden game folder, by content.
4. `retro_links.elf` checks the RetroArch paths, by content.

## `storage_map`: find a drive by its size

`/data/storages.map` has one line per drive: nickname, size in GB, and last mount.

```
# nickname   size_gb  last_dev
HD-500G      500      /mnt/usb0
HD-240G      240      /mnt/usb1
```

1. The payload reads the size of each mounted exFAT volume.
2. It matches each line to a volume. The tolerance is 2%.
3. It compares the new mount with the last mount.
4. It replaces the old `/mnt/usbN` with the new one in every file below.
5. It writes the new mount in the map.

It makes all replacements in one pass, from the old number. Two drives that trade
numbers are therefore both correct. If two lines match the same volume, it uses
neither.

| App | Files |
|---|---|
| RetroArch and ES-DE | `retroarch.cfg`, `es_settings.xml`, `es_systems.xml`, and the playlists |
| ProsperoEden | `prosperoeden.json` |
| EglantinePS5 | `eglantineps5.json` |

The log is `/data/storage-map.log`.

## `retro_links`: find the ROM folder by its content

1. The payload looks for `/mnt/usbN/retroarch`, from `usb0` to `usb7`.
2. It accepts a folder that has the `.ariel-retroarch` marker file. Without the
   marker, the folder must have both `arcade/` and `nes/`.
3. It reads the same RetroArch and ES-DE files as `storage_map`.
4. It changes only a path that does not exist, and only when the new path exists.

It corrects home screen tiles in the same way. A tile's `forward.txt` can name its
game on the drive, as the [NES tiles](NES-HOME-LINKS.md) do. The Atari tiles do not
need this, because their ROMs are in RetroArch's own `content/` folder.

It is a second check after `storage_map`. It does not need the drive's size. The log
is `retro-links.log` in the RetroArch folder.

`eden_links` uses the same idea for ProsperoEden. It looks for the `.ariel-eden`
marker, or for a folder with at least one `.nsp` file. It then sets `game_files`.

## Safety

- `storage_map` and `retro_links` write each file to a temporary name, and then
  rename it. A failed write leaves the old file in place.
- They keep every other byte of the file.
- When no drive moved, they write only to their logs.

## Evidence

- `storage_map` has corrected two real moves on the console. Each one changed 511
  paths in 14 files.
- `retro_links` has made two real corrections, of 510 paths and of 1 path.
- The host test `hostbuild/tests/retro_links_test.py` passes.

## Limits

- The payloads run only at boot. If a drive changes its number later, restart the
  console, or run the payloads again.
- The drive must be connected at boot.
- Two drives of about the same size cannot be told apart by `storage_map`.
- Only `retro_links` corrects home screen tiles. It reads the `PPSA99nnn` folders in
  `/data/homebrew`, and no others.

## Add a new file to the correction

1. Add the file to `retro_links.c`, next to the playlists.
2. Add a case for a moved drive to `retro_links_test.py`.
3. Build the payload and run the test.
4. Replace `retro_links.elf` in the `ps5_autoloader` folder of each drive.
5. Restart the console and read `retro-links.log`.

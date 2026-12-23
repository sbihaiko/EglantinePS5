# SMB share catalog read (#180)

This page describes how to start a Samba share on the Mac and how the PS5 reads one file from
that share through a Lua catalog. The catalog calls `smb.list` and `smb.read`, which the lua
adapter offers when `EDEN_CATALOG_SMB_READ=1`. The example catalog is in
`tools/catalog-examples/smb-share`.

## Mac side: start the share

1. Start Docker Desktop.
2. Run the script from the repository root:

   ```sh
   sh tools/start-samba-share.sh
   ```

   The shell script runs `tools/start-samba-share.py`. The script serves the folder `.scratch/smb-share` with the known test file `smb-test.nsp`
   (4096 bytes, SHA-256
   `7486da8f1e13943fae21a0b043f1e99640d7d8ebafb25266478b5cddae1272b5`). It starts the
   container `eglantineps5-smb-share` from the image `dperson/samba` and prints the address and
   login for the console:

   ```
   SMB share ready
   container: eglantineps5-smb-share (started)
   address: smb://192.168.1.20/games
   user: reader
   password: reader-pass
   folder: /path/to/repository/.scratch/smb-share
   file: smb-test.nsp (4096 bytes, sha256 7486da8f1e13943fae21a0b043f1e99640d7d8ebafb25266478b5cddae1272b5)
   ```

   The script is idempotent. A second run reuses a running container with the same name and
   configuration. It replaces a stopped container, or one that serves another folder, port or
   image.

   Options:

   - `--host <address>`: the Mac LAN address to print. The default comes from `ipconfig
     getifaddr en0`, then `en1`, then the default route.
   - `--port <port>`: the host port for SMB. The default is 445, and the address then has no
     port. Another port adds `:<port>` to the address.
   - `--dir <folder>`: the folder to serve. The default is `.scratch/smb-share`.
   - `--name <name>`: the container name. The default is `eglantineps5-smb-share`.
   - `--image <image>`: the Samba image. The default is `SAMBA_IMAGE`, then `dperson/samba`.
   - `--timeout <seconds>`: how long to wait for the SMB port. The default is 60.

3. Keep the Mac and the PS5 on the same network. If the Mac firewall asks, allow Docker.
4. Stop the share with `docker rm -f eglantineps5-smb-share`.

## Console side: install the catalog and the source

1. Copy the files of `tools/catalog-examples/smb-share` to the console:

   - `/data/eglantineps5/catalogs/smb-share/manifest.json`
   - `/data/eglantineps5/catalogs/smb-share/catalog.lua`

2. Add these lines to `/data/eglantineps5/env.txt`. The app reads them once at start, so restart
   the app after the edit.

   ```
   EDEN_CATALOG_SOURCES=1
   EDEN_CATALOG_LUA_ADAPTER=1
   EDEN_CATALOG_SMB_READ=1
   EDEN_CATALOG_SMB_TRACE=1
   ```

   `EDEN_CATALOG_SMB_TRACE` is off by default. It makes the SMB client write one `[remote]
   smb.list` line and one `[remote] smb.read` line for each call. The catalog also calls `log()`
   for its own lines.

3. Add the source to `/data/eglantineps5/config/remote/sources.json`. Put this object in the
   `sources` list, and use the address the script printed:

   ```json
   {
     "type": "catalog:smb-share",
     "name": "SMB Share",
     "url": "smb://192.168.1.20/games",
     "user": "reader",
     "password": "reader-pass"
   }
   ```

   If the port is not 445, use the address with the port, for example
   `smb://192.168.1.20:4455/games`.

## Console side: read the one file and record the log

1. Start EglantinePS5 and open **Downloads**.
2. Select the **SMB Share** source. The catalog calls `smb.list` on the share and shows
   `smb-test.nsp`.
3. Queue `smb-test.nsp` and let the download finish. The catalog calls `smb.read` from offset 0
   and passes the output stream; the file lands in `/data/eglantineps5/roms/smb-test.nsp`.
   `smb-test.nsp` is not a real game image, so the stream check says it could not be checked and
   keeps the file. That is expected for this test.
4. Copy the console log lines around the list and the read into issue #180. The lines to look
   for are:

   ```
   [remote] smb.list smb://192.168.1.20/games: 1 entries
   [remote] SMB Share: smb.list smb://192.168.1.20/games: 1 entries
   [remote] SMB Share: smb.list smb://192.168.1.20/games: smb-test.nsp (4096 bytes)
   [remote] smb.read smb://192.168.1.20/games/smb-test.nsp: offset=0 bytes=4096
   [remote] SMB Share: smb.read smb://192.168.1.20/games/smb-test.nsp offset=0
   [remote] SMB Share: smb.read smb://192.168.1.20/games/smb-test.nsp: ok
   ```

   The share address and the byte count come from the run. A failed call prints `[remote]
   smb.list ...: <error>` or `[remote] smb.read ...: <error>` instead.

## Host checks

- `python3 -B tools/test_start_samba_share.py` runs the Mac script against a fake `docker`
  command and a local listening socket.
- `python3 -B tools/check-smb-share.py` checks the example manifest and Lua catalog against
  contract v1, the `EDEN_CATALOG_SMB_TRACE` switch and the trace lines.
- `tools/check-remote.py` runs the SMB client cases against the Samba container when Docker is
  available.

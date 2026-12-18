# Catalogs

A catalog is a folder that lists games for the download sources of the emulator. The emulator reads
catalogs from `/data/eglantineps5/catalogs/<id>/` on the console. Each catalog folder holds a
`manifest.json` and one Lua script. The script calls the host API to list games, read covers, and
fetch files.

A catalog uses the `lua` adapter or the `http` adapter. Each switch turns on one part. Set each
switch that you need to `1`:

- `EDEN_CATALOG_SOURCES` enables catalog sources.
- `EDEN_CATALOG_LUA_ADAPTER` enables the Lua adapter.
- `EDEN_CATALOG_HTTP_ADAPTER` enables the HTTP adapter.
- `EDEN_CATALOG_FTP_READ` gives a script the `ftp.list` and `ftp.read` calls.
- `EDEN_CATALOG_SMB_READ` gives a script the `smb.list` and `smb.read` calls.

Each switch defaults to off. The emulator reads each switch once at start.

## Manifest

`manifest.json` has these fields:

| Field      | Required | Rule                                                              |
|------------|----------|-------------------------------------------------------------------|
| `id`       | yes      | Must equal the folder name. Only `a`-`z`, digits, and `-` are allowed. |
| `name`     | no       | Display name. Defaults to `id`.                                   |
| `version`  | no       | Text.                                                             |
| `contract` | yes      | Must be `1`.                                                      |
| `adapter`  | yes      | `lua`, or `http` (needs `EDEN_CATALOG_HTTP_ADAPTER`).             |
| `entry`    | yes      | `lua`: file name of the script in the same folder. `http`: the service's base URL, `http://` or `https://`. |
| `settings` | no       | List of settings the user fills in. See below.                    |

Each setting is an object with these fields:

- `key`: a name. The keys `type` and `name` are not allowed.
- `type`: one of `text`, `url`, `secret`, `number`, or `bool`.
- `label`: the text the user sees. Defaults to `key`.
- `required`: `true` or `false`.

The registry refuses a manifest that breaks a rule. It shows the reason, for example
`contract version not supported` or `adapter not supported in this version`.

Example, from `tools/catalog-examples/http-directory/manifest.json`:

```json
{
  "id": "http-directory",
  "name": "HTTP directory listing",
  "version": "1.0.0",
  "contract": 1,
  "adapter": "lua",
  "entry": "catalog.lua",
  "settings": [
    { "key": "url", "label": "Folder URL", "type": "url", "required": true },
    { "key": "user", "label": "User", "type": "text" },
    { "key": "password", "label": "Password", "type": "secret" }
  ]
}
```

## Contract v1

Contract v1 defines three operations. A script defines three local functions and returns a table
that holds them:

```lua
local function list(settings)
  -- returns an array of games
end

local function cover(settings, game)
  -- returns PNG or JPEG bytes, or nil and a reason
end

local function fetch(settings, game, file, offset, out)
  -- sends the bytes of file from offset to out
end

return { list = list, cover = cover, fetch = fetch }
```

- `list(settings)` returns a list of games. Each game has `id`, `name`, optional `title_id`,
  optional `cover`, and `files`. Each file has `id`, `name`, `size`, and `kind` (`game`, `update`,
  or `dlc`).
- `cover(settings, game)` returns the bytes of a PNG or JPEG picture, or nil and a reason.
- `fetch(settings, game, file, offset, out)` writes the bytes of `file`, from `offset`, into `out`.

Every game needs an `id`, a `name`, and at least one file that the emulator accepts. The emulator
accepts `.nsp`, `.xci`, and `.nup` file names. A failing operation returns nil and a reason text.

## HTTP adapter

The `http` adapter calls a web service. It runs no script. The manifest `entry` is the base URL of
the service, for example `https://nas.local:8080/games`. The adapter makes three requests:

- `GET <entry>/list` returns the games as JSON.
- `GET <entry>/cover?game=<id>` returns the picture bytes, PNG or JPEG. Any answer that is not 2xx
  means no picture.
- `GET <entry>/fetch?game=<id>&file=<id>` returns the bytes of the file. When the emulator asks
  from an offset above 0, it sends `Range: bytes=<offset>-`.

Only `list` returns JSON. `cover` and `fetch` return raw bytes.

A 206 answer continues the file. A 200 answer to a range request sends the whole file, so the
emulator restarts the file from byte 0.

A non-2xx answer fails the call with `the service answered status <code>`. When the JSON answer has
a text `error` field, its text follows after a colon.

The manifest for an `http` catalog has the same fields as for `lua`, with `adapter` set to `http`
and `entry` set to the base URL:

```json
{
  "id": "home-nas",
  "name": "Home NAS",
  "version": "1.0.0",
  "contract": 1,
  "adapter": "http",
  "entry": "https://nas.local:8080/games",
  "settings": [
    { "key": "user", "label": "User", "type": "text" },
    { "key": "password", "label": "Password", "type": "secret" }
  ]
}
```

When the source sets `user` or `password`, the adapter sends `Authorization: Basic` with them. The
emulator replaces each `secret` value with `***` in every error text. A `secret` value is stored as
plain text in `sources.json`.

The time limits match the Lua adapter (see Limits). A `list` or `cover` call that passes its limit
fails with `time limit`. A `fetch` fails with `time limit` when no bytes arrive for 30 seconds.

The JSON answer of `list` is an array of games:

```json
[
  {
    "id": "g1",
    "name": "HTTP Game",
    "title_id": "0100000000010000",
    "ids": { "igdb": "1234" },
    "identified": true,
    "cover": "c-1",
    "files": [
      {
        "id": "f1",
        "name": "HTTP Game [0100000000010000][v0].nsp",
        "size": 7000,
        "kind": "game",
        "hash": { "sha256": "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08" }
      }
    ]
  }
]
```

- `id` and `name` are text.
- `title_id`, `ids`, `identified`, `cover`, and `hash` are optional.
- `ids` holds text values, for example `"igdb": "1234"`.
- `identified` is `true` when the name comes from a metadata provider, not from a file name.
- `cover` is the service's own id for the picture.
- `size` is a whole number of bytes. `0` means unknown.
- `kind` is `game`, `update`, or `dlc`.
- `hash` names one algorithm: `sha256`, `sha1`, `md5`, or `crc32`, with lower-case hex text.

## Host API

The script can call these functions. No other library is available.

- `http.get(url, options)` returns a status and a body. Options: `headers` (a table of strings),
  `offset` (first byte to read), and `to` (the download handle that receives the bytes).
- `http.head(url, options)` returns a status and the content length. Option: `headers`.
- `ftp.list(url, options)` returns a list of `{name, size, dir}` entries.
- `ftp.read(url, options)` returns the bytes, or `true` with `to = out`.
- `smb.list(url, options)` returns a list of `{name, size, dir}` entries.
- `smb.read(url, options)` returns the bytes, or `true` with `to = out`.
- `json.encode(value)` and `json.decode(text)`.
- `log(text)` writes a line to the emulator log. Line breaks become spaces.
- `stopped()` returns true when the user stops the operation.
- `out:restart()` tells the emulator that the catalog restarts from byte 0. The emulator then
  discards the bytes it has. Use it when the server ignores `offset`.

`ftp.list` and `ftp.read` exist only when `EDEN_CATALOG_FTP_READ` is `1`.
`smb.list` and `smb.read` exist only when `EDEN_CATALOG_SMB_READ` is `1`.

The sandbox removes `io`, `os`, `package`, `debug`, `require`, `dofile`, `loadfile`, and
`coroutine`.

### Shared rules of the FTP and SMB calls

The four calls take a URL and an optional options table. The URL must be a string.
A failed call returns `nil` and an error text.

The options table takes `user` and `password` as text for all four calls. `ftp.read` and
`smb.read` also take `offset` and `to`:

- `offset`: a whole number, 0 or greater. The default is 0. It is the first byte to read.
- `to`: the download handle of the `fetch` operation. It receives the bytes.

A bad argument gives one of these errors:

- the first argument is not text: `ftp.list needs a URL`, `ftp.read needs a URL`,
  `smb.list needs a URL`, or `smb.read needs a URL`.
- the options are not a table: `the options must be a table`.
- `user` or `password` is not text: `user must be text` or `password must be text`.
- `offset` is not a whole number or is negative:
  `offset must be a whole number, not negative`.
- `to` is not the download handle of this operation: `the download handle is not valid`.

A `secret` setting value shows as `***` in logs and error texts.
The `password` option shows as `***` in error texts.

While a call waits on the server, it asks the stop request at least once per second.
A stop request ends the call with `Stopped`.
A passed `time limit` or `instruction limit` ends the call with that text.
A stopped download handle ends the call with `Stopped` or `the download stopped`.

### `ftp.list(url, options)`

Arguments:

- `url`: text. It must start with `ftp://` and name a host. The URL can give a port (default 21)
  and a folder path (default `/`).
- `options`: an optional table with `user` and `password`. The defaults are `anonymous` and
  `anonymous@`.

Return value: on success, an array of entries. Each entry is a table with `name` (text), `size`
(bytes), and `dir` (`true` for a folder). An entry for a folder has `size` 0. The call skips `.`
and `..`.

Secret values: a `secret` setting value shows as `***` in logs and error texts. The `password`
option shows as `***` in error texts of this call.

Errors: the call returns `nil` and an error text when:

- the URL is not valid: `the URL must start with ftp://`, `the URL has no host`, or
  `the path has a line break`.
- the connection fails or closes: `the FTP server name is not known`,
  `the FTP server did not accept the connection`, `the FTP connection failed`,
  `the FTP connection closed while sending`, `the FTP server closed the connection`, or
  `the FTP server sent a reply without a code`.
- the login or a setup command fails: `the FTP server did not greet: <reply>`,
  `the FTP server refused the login: <reply>`,
  `the FTP server did not set binary transfers: <reply>`, or
  `the FTP server did not enter passive mode: <reply>`.
- the server cannot list the folder: `the FTP server could not list the folder: <reply>` or
  `the FTP server did not finish the listing: <reply>`.
- the call stops or passes a limit: `Stopped`, `time limit`, or `instruction limit`.

### `ftp.read(url, options)`

Arguments:

- `url`: text. It must start with `ftp://` and name a host. The URL can give a port (default 21)
  and a file path.
- `options`: an optional table with `user`, `password`, `offset`, and `to`. The defaults for
  `user` and `password` are `anonymous` and `anonymous@`. `offset` defaults to 0.

Return value:

- with `to`: `true`; the bytes go to the download handle.
- without `to`: one string with the bytes from `offset` to the end of the file.

Without `to`, a file larger than 32 MiB fails with `the answer is larger than the memory limit`.

Secret values: a `secret` setting value shows as `***` in logs and error texts. The `password`
option shows as `***` in error texts of this call.

Errors: the call returns `nil` and an error text when:

- the URL, connection, login, or setup command fails, with the matching errors of `ftp.list`.
- the server answers `SIZE` with 213 and `offset` is greater than the file size:
  `the offset is past the end of the file`.
- the server cannot resume the file: `the FTP server cannot resume the file: <reply>`.
- the server cannot send the file: `the FTP server could not send the file: <reply>` or
  `the FTP server did not finish the file: <reply>`.
- the file is larger than the memory limit and the call has no `to`:
  `the answer is larger than the memory limit`.
- the call stops or passes a limit: `Stopped`, `time limit`, or `instruction limit`.
- the download handle stops: `Stopped` or `the download stopped`.

### `smb.list(url, options)`

Arguments:

- `url`: text. It must start with `smb://` and name a host and a share, as
  `smb://host[:port]/share/path`. The path after the share is optional.
- `options`: an optional table with `user` and `password`. The defaults are empty text. An empty
  `user` signs in as a guest.

Return value: on success, an array of entries. Each entry is a table with `name` (text), `size`
(bytes), and `dir` (`true` for a folder). The call skips `.` and `..`.

Secret values: a `secret` setting value shows as `***` in logs and error texts. The `password`
option shows as `***` in error texts of this call.

Errors: the call returns `nil` and an error text when:

- the URL is not valid: `the SMB URL must start with smb://`, `the SMB URL names no host`, or
  `the SMB URL names no share`.
- the client cannot start: `the SMB client could not start`.
- the connection fails: `the SMB connection failed`.
- the share fails: `the SMB share could not be reached` or `the SMB share refused the login`.
- the folder cannot be opened: `the SMB folder could not be opened`.
- the call stops or passes a limit: `Stopped`, `time limit`, or `instruction limit`.

When libsmb2 gives an error text, that text replaces the fallback above.

### `smb.read(url, options)`

Arguments:

- `url`: text. It must start with `smb://` and name a host and a share, as
  `smb://host[:port]/share/path`. The path names the file to read.
- `options`: an optional table with `user`, `password`, `offset`, and `to`. The defaults for
  `user` and `password` are empty text. An empty `user` signs in as a guest. `offset` defaults
  to 0.

Return value:

- with `to`: `true`; the bytes go to the download handle.
- without `to`: one string with the bytes from `offset` to the end of the file.

Without `to`, a file larger than 32 MiB fails with `the answer is larger than the memory limit`.

Secret values: a `secret` setting value shows as `***` in logs and error texts. The `password`
option shows as `***` in error texts of this call.

Errors: the call returns `nil` and an error text when:

- the URL, client, connection, or share fails, with the matching errors of `smb.list`.
- the file cannot be opened: `the SMB file could not be opened`.
- the file cannot be read: `the SMB file could not be read`.
- the file is larger than the memory limit and the call has no `to`:
  `the answer is larger than the memory limit`.
- the call stops or passes a limit: `Stopped`, `time limit`, or `instruction limit`.
- the download handle stops: `Stopped` or `the download stopped`.

When libsmb2 gives an error text, that text replaces the fallback above.

## Limits

- Memory: 32 MiB for each call.
- Instructions: 1 000 000 000 Lua instructions for each call.
- Time for each call: `list` 60 seconds, `cover` 15 seconds, and `fetch` 30 seconds without bytes.

When a call passes a limit, the emulator stops it and reports the operation as failed.

## Sandbox and network access

The script runs in a Lua 5.4 state without the libraries listed above. It has no file access.
It reaches the network only through `http.get` and `http.head`, and through the FTP and SMB calls
that their switches enable.

A catalog can send its settings to any host. The script builds each URL, each header, and each
login itself. So a catalog can send a `user` and a `password` setting to a host that the user did
not choose. Install only catalogs that you trust. The `secret` type hides the value in logs and
errors. It does not stop a catalog from sending the value to another host.

## Check a catalog on the Mac

`tools/catalog-check` runs a catalog with the same registry, adapter, and host API that the emulator
uses. It runs `list`, `cover`, and `fetch`, and prints each operation as `pass` or `fail`:

```sh
tools/catalog-check tools/catalog-examples/http-directory --set url=http://127.0.0.1:8000/
```

Options:

- `--set key=value` sets one setting. Repeat it for each setting.
- `--save-dir DIR` writes the file that `fetch` assembled after a stop and a resume.

Exit codes:

- `0`: every operation passes.
- `1`: an operation fails, or the registry refuses the manifest. The reason prints on that line.
- `2`: the build failed, or the arguments are wrong. The output names the missing input.

Secret values print as `***`.

The tool needs libcurl and OpenSSL headers and libraries, nlohmann/json, the Lua 5.4.7 source, and
libsmb2 5.0.0. Run `python3 tools/deps.py fetch lua` and `python3 tools/deps.py fetch libsmb2` to
fetch Lua and libsmb2. Set `JSON_INCLUDE` for nlohmann/json, `OPENSSL_INCLUDE` and
`OPENSSL_LIBRARY` for OpenSSL, `CURL_INCLUDE` and `CURL_LIBRARY` for libcurl, `LUA_INCLUDE` for
Lua, and `SMB2_DIR` for libsmb2 when they live in other places. The built binary is cached in the
system temp folder, so the tool writes nothing into the repository.

The example catalog reads one folder at `url` and does not read subfolders. Each `.nsp` or `.xci`
file is one game. The game name is the file name without the bracket parts and the extension. The
`title_id` is the 16-hex-digit ID in square brackets. A file whose ID ends in `800` is an `update`
of the game whose ID ends in `000`. The catalog lists no DLC, covers, or hashes. It reads each size
with `http.head` and sets no `identified` field.

To test the example catalog, serve a folder with `.nsp` or `.xci` files over HTTP:

```sh
python3 -m http.server 8000 --directory /path/to/games
```

Then run `tools/catalog-check` as shown above. The tests are in `tools/test_catalog_check.py`.
`tools/check-remote.py` also serves a temporary folder as an HTTP directory listing and runs the
example catalog through the host check with a full download and a resume from an offset.

## Upload to the console

1. Connect to the console over FTP.
2. Create the folder `/data/eglantineps5/catalogs/<id>/`. Use the same `<id>` as the manifest.
3. Copy `manifest.json` and the Lua script into that folder.
4. Start the emulator with `EDEN_CATALOG_SOURCES=1` and `EDEN_CATALOG_LUA_ADAPTER=1`.
5. Add `EDEN_CATALOG_FTP_READ=1` for `ftp.*` calls, or `EDEN_CATALOG_SMB_READ=1` for `smb.*` calls.

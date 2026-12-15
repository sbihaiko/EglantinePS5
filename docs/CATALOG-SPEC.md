# Catalog sources: specification (draft)

Status: draft for the owner's review. Nothing is implemented. Issues #160 to #166 are on hold until this document is approved.

## 0. Owner decisions, 2026-12-15

1. The first release has the `lua` adapter only. The contract stays adapter-agnostic, so `http` and `sprx` can come later without a contract change.
2. A download pauses when a game starts, and it continues from its offset when the game ends.
3. A title on several sources downloads from the source with the highest priority in Settings. The "Download options" panel lets the player change the source of one download.
4. The store is a new launcher tab "Store". The Library shows only the games on the console and the games that download now.
5. The download checks a file's hash only when the catalog gives one. Without a hash, it checks the size.
6. The Lua host API in release 1 has HTTP and HTTPS, FTP, and SMB. NFS is later.
7. The example catalog reads an HTTP directory listing.

## 1. Goal

A player adds a download source to EglantinePS5 without a new build of the emulator. A person writes a catalog that maps a site or a network folder to one contract, and uploads the catalog to the PS5. All catalogs feed one store. The emulator owns the download, the resume, the install, and the covers.

## 2. Non-goals

- The project ships no catalog of any site. It ships one example catalog that reads a folder on the player's own local network.
- The project hosts no game files and lists no game files.
- The catalog does not install, mount, or start games. The emulator does these steps.

## 3. Terms

| Term | Meaning |
|---|---|
| Catalog | A folder on the PS5 with a manifest and an implementation of the contract. |
| Adapter | The part of the emulator that runs one kind of catalog. Release 1 has `lua`. `http` and `sprx` are later adapters. |
| Source | One configured instance of a catalog, with its settings (`sources.json`). One catalog can have several sources, for example two servers. |
| Store | The one list of the games of all sources, beside the games on the console. |
| Title | One game in the store. The same game on several sources is one title. |

## 4. Architecture

```
 catalogs/<id>/manifest.json ──► Registry ──► Adapter (lua | http | sprx)
                                                   │ implements Source (headless/remote/source.h)
 config/remote/sources.json ──► one Source per entry ┘
                                                   ▼
                     Remote (remote.cpp): merge, queue, download, resume, install
                                                   ▼
                              Store screen, Downloads screen, Library tiles
```

- The registry reads each catalog folder at start and when the player opens Settings > Download sources.
- Each adapter turns a catalog plus its settings into a `Source`. The rest of `remote.cpp` stays the same.
- The built-in RomM backend stays a compiled backend. It is not a catalog.

## 5. Catalog package

A folder `/data/eglantineps5/catalogs/<id>/`. The player uploads it over FTP.

`manifest.json`:

```json
{
  "id": "home-nas",
  "name": "Home NAS",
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

- `id`: lower-case letters, digits, and `-`. It equals the folder name.
- `contract`: the contract version that the catalog implements.
- `entry`: a file in the folder (`lua`, `sprx`) or a URL (`http`).
- `settings`: the fields that Settings > Download sources asks for. Types: `text`, `url`, `secret`, `number`, `bool`.
- A `secret` value is stored in `sources.json` as the other credentials are, and it is never written to a log.

## 6. Contract v1

Three operations. They match `Source` in `headless/remote/source.h`.

### 6.1 `list() -> games`

```json
[{
  "id": "g-123",
  "name": "Game Name",
  "title_id": "0100000000010000",
  "ids": { "igdb": "1234" },
  "cover": "c-123-v2",
  "files": [
    { "id": "f-1", "name": "Game Name [0100000000010000][v0].nsp", "size": 1234567, "kind": "game",
      "hash": { "sha256": "9f86d08..." } },
    { "id": "f-2", "name": "Game Name [0100000000010800][v65536].nsp", "size": 4567, "kind": "update" }
  ]
}]
```

- `title_id`, `ids`, `cover`, and `hash` are optional. `size` is `0` when the catalog does not know it.
- `hash` names one algorithm: `sha256`, `sha1`, `md5`, or `crc32`.
- `kind` is `game`, `update`, or `dlc`.
- The emulator ignores files of other kinds and formats it cannot use.

### 6.2 `cover(game) -> bytes`

The bytes of a PNG or JPEG picture, or "none". The emulator scales and caches the picture. A new `cover` id makes the emulator fetch the picture again.

### 6.3 `fetch(game, file, offset) -> bytes`

The bytes of the file from `offset`. When the catalog cannot start at `offset`, it says so, and the emulator restarts the file from byte 0. The emulator can stop a fetch at any time.

### 6.4 Errors and time limits

- Each operation returns a short error text in English when it fails.
- Time limits: `list` 60 s, `cover` 15 s, `fetch` 30 s without bytes. A limit that passes is an error on the source.

## 7. Adapters

Release 1 has `lua` only. The table keeps `http` and `sprx` to show that the contract does not depend on one adapter. A manifest with `adapter` other than `lua` is refused in release 1, with the reason "adapter not supported in this version".


| Adapter | Runs where | Written in | Isolation | Network access |
|---|---|---|---|---|
| `lua` | PS5, in the emulator | Lua 5.4 | Sandbox: no `io`, `os`, `package`, `debug`, or file `load`. An instruction limit per call. | Host calls only: HTTP and HTTPS with ranges, FTP, SMB. |
| `http` | Another machine (NAS, PC) | Any language | Full: a separate machine. | Its own. |
| `sprx` | PS5, in the emulator process | C, C++ (PS5 SDK) | None: a fault stops the emulator. | Its own sockets. |

- `lua` host API, release 1: `http.get(url, {range, headers})` (HTTP and HTTPS), `ftp.list(path)` and `ftp.read(path, offset)`, `smb.list(path)` and `smb.read(path, offset)`, `json.encode` and `json.decode`, `log(text)`, `stopped()`. NFS is later.
- `http` wire format: `GET /list`, `GET /cover?game=`, `GET /fetch?game=&file=` with an HTTP `Range` header. The JSON shapes are those of section 6.
- `sprx` ABI: a C header in `headless/remote/plugin/` with an ABI version, and three exported functions. The emulator refuses a module whose ABI version differs, or one with a missing function.

## 8. One store

- The Library shows the games of every source in one list, beside the games on the console.
- The same game on several sources is one title (`SameGame` in `remote.h`). Rule order: `title_id`, then a shared metadata id, then the name.
- A game already on the console is not offered again. A newer update or a DLC that is not on the console is offered.
- A title that several sources have downloads from the source with the highest priority. The player sets the priority in Settings > Download sources (the order of the list). The "Download options" panel changes the source of one download.
- When a download from one source fails, the player can retry it from another source that has the title.

## 9. Download lifecycle

States of a title: `Available` → `Queued` → `Downloading` → `Verifying` → `Installed`. Also `Paused` and `Failed`.

- A title that is not `Installed` does not start. Its tile shows the state and the percent, and opens the Downloads screen.
- The queue runs one file at a time. The player reorders the waiting items.
- A stop (pause, network loss, emulator exit) keeps the partial file. The next start continues from its offset.
- `Verifying` checks the size. It checks the hash only when the catalog gives one; a file without a hash is not refused. A file that fails goes to `Failed` with the reason.
- The emulator moves a finished file into `roms/` or `updates/` in one step. A partial file never shows in the Library as a game.
- A download pauses when a game starts, and it continues from its offset when the game ends.

## 10. Screens

Visual reference: Orbit Store (https://github.com/saawant12/orbit-store-ps5), for the layout only. No code, asset, or catalog of it is used.

Release 1 adds a launcher tab "Store" with screens 1 to 4. The Library shows only the games on the console and the games in the queue.

1. Store: a grid of covers for all titles. Search by name or title ID. Filters: source, format, kind, state.
2. Title page: cover, name, size, the sources that have it, updates, and DLC. A main "Download" button. A "Download options" panel when several sources have the title. "Get everything" queues the game, its updates, and its DLC.
3. Downloads: tabs Active, Finished, and Failed. Each item shows percent, speed, ETA, size, and its source. Pause, resume, cancel, retry, and reorder.
4. Space check: before an item enters the queue, the screen shows the free space now, the space the queue needs, and the free space after it. An item that does not fit is refused.
5. Settings > Download sources: the installed catalogs, their sources, a test button per source, and the last error of each source.

## 11. Security

- A catalog is code that the player installs. The emulator runs it only after the player adds a source for it.
- `lua` and `http` cannot read the console's files. `sprx` can, and the settings screen marks it as "native, not isolated".
- Credentials stay in `config/remote/sources.json`. No log line and no error text shows a `secret` value.

## 12. Versioning

- `contract` is an integer. The emulator supports a list of versions and refuses the others with a clear reason.
- A new optional field does not change the version. A removed or changed field changes it.

## 13. Tooling

- `tools/catalog-check <folder>` runs a `lua` catalog on the Mac against the contract, and reports each operation as pass or fail.
- The example catalog reads an HTTP directory listing (for example `python3 -m http.server`, or the web server of a NAS).
- `docs/` explains how to write, check, and upload a catalog.

## 14. Delivery order

Release 1:

1. Registry, manifest, the `catalog:<id>` source type, and the one store (#161).
2. The `lua` adapter (#163).
3. Download states, the Store tab, and the Downloads screen (#166).
4. `catalog-check` and the example catalog (#165).

Later: the `http` adapter (#162) and the `sprx` adapter (#164).

## 15. Open questions for the owner

None. Section 0 records the answers.

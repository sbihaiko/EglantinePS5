# Catalog sources: specification

A copy of spec issue #160. The issue is the source of truth.


## Problem Statement

A player can download games only from the source type compiled into EglantinePS5: RomM. To use another site or a network folder, the player must change the emulator and build it again. The player sets up a source by hand: the player writes `sources.json` and uploads it over FTP.

The launcher already has a download flow, and this spec extends it. The Library lists the games of the sources beside the games on the console, with the state, the percent, and a progress bar on the row. A dialog asks for the source when several sources have the game, and a download dialog shows the progress and starts the game when the download ends. Settings > Downloads shows the sources, their errors, and the queue, with cancel and retry.

This flow has limits. The Library mixes the installed games with every game on the sources, so a long source list hides the installed games. The Library has no search and no filter. The queue has no pause and no reorder. The space check runs only when a file starts to download, not when an item enters the queue. A title has no default source: the launcher asks each time.

## Solution

A catalog is a small Lua program that a person writes and uploads to the PS5 over FTP. It maps a site or a network folder to one contract: list the games, give a cover, and send the bytes of a file. The player adds a source for a catalog in Settings, and can add several sources. All sources feed one store in a new launcher tab, "Store". The emulator owns the queue, the download, the resume, the check, and the install. A game that is not installed shows its download state and does not start. The launcher already has a download flow for RomM sources; the Store, the Downloads screen, and the source screens extend this flow and do not replace it.

Orbit Store (https://github.com/saawant12/orbit-store-ps5) is the visual reference for the layout of the store and downloads screens. No code, asset, or catalog of it is used. The screens follow the EglantinePS5 launcher design (the Eglantine theme roles, the Montserrat type sizes, the panels, rows, and focus ring). The prototypes are in the "Prototypes" section below.

### Owner decisions, 2026-12-15

1. Release 1 has the `lua` adapter only. The contract does not depend on the adapter, so an `http` adapter and an `sprx` adapter can come later without a contract change.
2. A download pauses when a game starts, and it continues from its offset when the game ends.
3. A title on several sources downloads from the source with the highest priority (the order in Settings). The "Download options" panel changes the source of one download.
4. The store is a new launcher tab "Store". The Library shows only the games on the console and the games in the queue.
5. The download checks a file's hash only when the catalog gives one. Without a hash, it checks the size.
6. The Lua host API in release 1 has HTTP and HTTPS, FTP, and SMB. NFS is later.
7. The example catalog reads an HTTP directory listing.
8. The project ships no catalog of any site.
9. One press on "Download" downloads from the source with the highest priority. Square opens the "Download options" panel, which picks another source. This changes the behaviour of today, where a dialog asks each time.
10. "Play when downloaded" stays in the Library. The Store title page has "Download and play" beside "Download".
11. Each operation call of a catalog has its own Lua state.
12. Each Lua state has a memory limit of 32 MB.
13. An update or a DLC is offered by its file name. No version number is compared.
14. The Finished list keeps the last 50 finished items.

## User Stories

1. As a player, I want to upload a catalog folder to the PS5 over FTP, so that I can add a download source without a new emulator build.
2. As a player, I want each installed catalog to show as a source type in Settings > Downloads, so that I can add a source for it.
3. As a player, I want to fill in the fields that the catalog asks for (URL, user, password), so that the catalog can reach my site or folder.
4. As a player, I want to add two sources of the same catalog (for example two servers), so that both feed the store.
5. As a player, I want to add sources of different catalogs, so that all my places feed one store.
6. As a player, I want a "Test" button on each source, so that I know that the source answers before I browse.
7. As a player, I want the last error of each source in Settings, so that I can fix a source that fails.
8. As a player, I want to order my sources, so that the first one is the default download source.
9. As a player, I want a "Store" tab in the launcher, so that I can browse the games I can download.
10. As a player, I want one grid of all games of all sources, so that I do not browse each source alone.
11. As a player, I want the same game on two sources to show once, so that the store has no duplicates.
12. As a player, I want a game already on the console to show "Installed", so that I do not download it again.
13. As a player, I want a newer update or a missing DLC of an installed game to be offered, so that I keep my games current.
14. As a player, I want to search the store by name or title ID, so that I find a game fast.
15. As a player, I want filters by source, format, kind, and state, so that I can narrow a long list.
16. As a player, I want covers in the store grid, so that I can recognize games.
17. As a player, I want a title page with the cover, name, size, sources, updates, and DLC, so that I know what I download.
18. As a player, I want one "Download" button on the title page, so that a download starts with one press.
19. As a player, I want a "Download options" panel when several sources have the title, so that I can pick the source of this download.
20. As a player, I want "Get everything", so that the game, its updates, and its DLC enter the queue in order.
21. As a player, I want a space check before an item enters the queue, so that I do not fill the disk.
22. As a player, I want an item that does not fit to be refused with the free space shown, so that I know how much space to free.
23. As a player, I want a Downloads screen with Active, Finished, and Failed tabs, so that I can follow every download.
24. As a player, I want percent, speed, ETA, size, and source on each active item, so that I know when the game is ready.
25. As a player, I want to pause, resume, and cancel a download, so that I control the network and the disk.
26. As a player, I want to reorder the waiting items, so that the game I want first downloads first.
27. As a player, I want a paused or stopped download to continue from its offset, so that I do not download the same bytes again.
28. As a player, I want a download to pause when a game starts and to continue when the game ends, so that the download does not slow the game.
29. As a player, I want a failed item to show its reason and a "Retry" button, so that I can try again.
30. As a player, I want to retry a failed item from another source that has the title, so that one broken source does not block me.
31. As a player, I want the Library row of a game in the queue to show its state and percent, so that I see progress from the Library.
32. As a player, I want a game that is not installed never to start before its download ends, so that I never start a partial file.
33. As a player, I want a finished file to be checked by size, and by hash when the catalog gives one, so that a broken file does not install.
34. As a player, I want a finished file to move into the game files folder in one step, so that a partial file never shows as a game.
35. As a player, I want a catalog that fails or hangs to show an error on its source, so that the emulator keeps running.
36. As a player, I want a catalog with an unknown contract version or adapter to be refused with a reason, so that I know what to update.
37. As a player, I want my source passwords kept out of every log and error text, so that my credentials stay private.
38. As a catalog author, I want a documented contract with JSON shapes, so that I can write a catalog without the emulator source.
39. As a catalog author, I want a manifest that declares the settings fields, so that Settings asks the player for what my catalog needs.
40. As a catalog author, I want host calls for HTTP and HTTPS with ranges, FTP, and SMB, so that my catalog can read sites and network folders.
41. As a catalog author, I want JSON encode and decode, a log call, and a stop check in the host API, so that my catalog can parse answers and stop when asked.
42. As a catalog author, I want `catalog-check` on my Mac, so that I can test my catalog against the contract before I upload it.
43. As a catalog author, I want an example catalog that reads an HTTP directory listing, so that I can start from working code.
44. As a catalog author, I want clear time limits per operation, so that I know how long a list or a fetch may take.
45. As a catalog author, I want my catalog to say that it cannot start at an offset, so that the emulator restarts the file instead of failing.
46. As a maintainer, I want catalogs to plug in as one more `Source`, so that the download manager has no code for a specific catalog.
47. As a maintainer, I want the Lua runtime sandboxed (no file, process, or module access), so that a catalog cannot harm the console.
48. As a maintainer, I want an instruction limit and a memory limit per Lua call, so that a catalog cannot hang the launcher or use all the memory.
49. As a maintainer, I want a contract version in each manifest, so that the contract can change without breaking old catalogs silently.
50. As a player, I want to edit and remove a source in Settings, so that I do not edit `sources.json` by hand.
51. As a player, I want "Download and play" on the title page and "Play when downloaded" in the Library, so that the game starts when its download ends.

## Implementation Decisions

### What exists today

These facts come from the code. The decisions below build on them.

- RomM is the only source type. The FTP code of the emulator is not a source: it only writes a download to the drive through the FTP server of the console.
- The emulator has no FTP client that lists or reads a remote server, and it has no SMB client.
- The HTTP client reads from an offset and stops a transfer that gets no bytes for 30 s. It sends one authorization header and no other custom header.
- The player writes `sources.json` by hand. Settings > Downloads shows the sources with their game counts and errors, a "Read the lists again" action, and the queue.
- The Library is a list of rows. It lists the games of the sources beside the games on the console. A source game shows "Not on the console", and a queued game shows its state, percent, and progress bar.
- This spec moves the games that are only on a source from the Library to the Store (owner decision 4). This is a change of the behaviour of today.
- The "Download from" dialog asks for the source when several sources have a game. No default source exists.
- The download dialog shows the progress, the speed, the time left, and the source. It starts the game when the download ends ("Download and play", "Play when downloaded").
- The queue item is one game with all of its files. The queue has the operations add first, add last, cancel, and retry. It has no pause, no reorder, and no Finished list.
- The space check runs when a file starts to download, with a spare of 256 MB. No check runs when an item enters the queue.
- A download already stops when a game starts, and it continues when the launcher is back. It fetches the last 4 MB again.
- The existing contents check reads an NSP or XCI file while it downloads, and it deletes a damaged file.
- A title already lists its sources in the order of `sources.json`.

### Modules

- **Catalog registry (new):** reads each catalog folder in the `catalogs` folder of the EglantinePS5 data folder, checks the manifest, and gives each valid catalog a source type `catalog:<id>`. It reads the folders at start and when the player opens Settings > Downloads. A refused catalog keeps its reason for Settings.
- **Adapter interface (new):** an adapter turns one catalog plus the settings of one source into one `Source`. The registry picks the adapter from the manifest.
- **Lua adapter (new):** an embedded Lua 5.4 runtime. Each operation call runs in its own Lua state, because a list and a fetch of one source can run at the same time on two threads. A script keeps no data between calls.
- **Lua host API (new):** the calls that the adapter gives a script. HTTP and HTTPS use the existing HTTP client, which gains custom headers. The FTP read client and the SMB client are new.
- **Remote (existing, extended):** the backends table learns the `catalog:<id>` type. The merge of titles across sources (`SameGame`) and the install step stay as they are. The queue changes: a queue item holds the files that the player picked, and the queue gains pause, resume, reorder, a source change, a Finished list, and a hash check. A source file gains an optional hash.
- **Launcher (existing, extended):** the existing download flow stays the base. New: the Store tab with the store grid, search, filters, and the title page; the Downloads screen, which takes the queue out of Settings > Downloads and adds tabs, pause, and reorder; the space check before the queue. Changed: the Library lists only installed games and games in the queue, one press downloads from the default source, and the "Download from" dialog becomes the "Download options" panel. The download dialog stays for "Download and play" and "Play when downloaded". Settings > Downloads keeps its source list and errors, and gains add, edit, remove, test, and order.
- **catalog-check tool (new):** runs a `lua` catalog on the Mac against the contract with the same host API.

### Manifest (schema)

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
- `contract`: release 1 accepts `1` only. Another value is refused with the reason "contract version not supported".
- `adapter`: release 1 accepts `lua` only. Another value is refused with the reason "adapter not supported in this version".
- `entry`: one file in the catalog folder. A catalog cannot load a second script file.
- `settings` types: `text`, `url`, `secret`, `number`, `bool`. The keys `type` and `name` are refused, because a source entry in `sources.json` already uses them.
- A source entry in `sources.json` has the type `catalog:<id>`, a name, and one value per settings key.
- A `secret` value is stored as plain text with the other source settings. The emulator replaces each `secret` value with `***` in every log line and every error text of that source.
- The address that Settings shows for a source is its first `url` setting without the user and the password. Without a `url` setting, it is the catalog name.

### Contract v1

The three operations of the existing `Source` interface.

1. `list() -> games`:

```json
[{
  "id": "g-123",
  "name": "Game Name",
  "title_id": "0100000000010000",
  "ids": { "igdb": "1234" },
  "identified": true,
  "cover": "c-123-v2",
  "files": [
    { "id": "f-1", "name": "Game Name [0100000000010000][v0].nsp", "size": 1234567, "kind": "game",
      "hash": { "sha256": "9f86d08..." } },
    { "id": "f-2", "name": "Game Name [0100000000010800][v65536].nsp", "size": 4567, "kind": "update" }
  ]
}]
```

   `title_id`, `ids`, `identified`, `cover`, and `hash` are optional. `identified` is `true` when the name comes from a metadata provider and not from a file name. `size` is `0` when unknown. `kind` is `game`, `update`, or `dlc`. `hash` names one of `sha256`, `sha1`, `md5`, `crc32`, as lower-case hex text.

   The emulator keeps only the files with the extension `.nsp`, `.xci`, or `.nup` and a name without a path. It drops a game that has no `game` file. When a game has two `game` files, it keeps the larger one.

2. `cover(game) -> bytes`: a PNG or JPEG picture, or none. A new `cover` id makes the emulator fetch the picture again.
3. `fetch(game, file, offset) -> bytes`: the bytes from `offset`. When the catalog cannot start at `offset`, it says so, and the emulator restarts the file from byte 0.

Errors are short English texts. Time limits: `list` 60 s, `cover` 15 s, `fetch` 30 s without bytes. A limit that passes is an error on the source. A host check can shorten these limits, so that a test does not wait 60 s.

### Lua script (release 1)

- The entry script returns a table with the functions `list`, `cover`, and `fetch`.
- Each function gets the settings of the source as its first argument.
- `list` returns the games as Lua tables in the shape of contract v1. `cover` returns the picture bytes as one string.
- `fetch` also gets a download handle. A host read call that gets this handle sends the bytes to the download and not to the script, so that no game file passes through the Lua memory.
- The script tells the download handle when the bytes start at byte 0 and not at `offset`. An HTTP answer with the whole file to a request from an offset does this automatically.
- A function reports an error when it returns nil and an error text.

### Lua host API (release 1)

The calls are `http.get`, `http.head`, `ftp.list`, `ftp.read`, `smb.list`, `smb.read`, `json.encode`, `json.decode`, `log`, and `stopped`. Each network call takes a URL and an options table (offset, headers, user, password, download handle). Ticket #163 owns the exact signatures, and the document of ticket #165 publishes them.

### Lua sandbox

- The sandbox removes `io`, `os`, `package`, `debug`, `require`, `dofile`, `loadfile`, and the load of binary chunks.
- An instruction hook checks the stop request and the time limit of the operation. After the limit passes, every later hook stops the script again, so that a script cannot catch the error and continue.
- Each host call has its own timeout and asks the stop request at least one time per second, because the instruction hook does not run during a host call.
- Each Lua state has a memory limit of 32 MB. This value is not yet measured on the console.
- The sandbox does not limit the hosts that a catalog reaches. A catalog can send its settings, with the password, to any host. The player must trust a catalog as the player trusts any program.

### One store

- The same game on several sources is one title. `SameGame` asks in this order, and the first thing that both games know decides: the title ID; an id at a metadata provider that both games have; the name, only when both games are `identified`; else the file name of the game file.
- Two games of one source are never one title.
- A game is on the console when its game file name, its title ID, or its `identified` name matches a game on the console. The Store shows it with the label "Installed".
- An update file or a DLC file of an installed game is offered when no file with its name is in the updates folder. Release 1 does not compare version numbers.
- The default download source of a title is the first source in the order of Settings that has it. The order of Settings is the order of `sources.json`. No other priority value exists.

### Download lifecycle

States of a title: `Available` → `Queued` → `Downloading` → `Installed`; also `Verifying`, `Paused`, and `Failed`.

- A queue item is one title from one source with the files that the player picked. "Download" picks the game file. "Get everything" picks the game file, each update file, and each DLC file.
- One file downloads at a time. Waiting items can be reordered.
- A stop keeps the partial file. The next start continues from its offset minus the 4 MB that the emulator fetches again.
- `Paused` is the state after the player pauses an item. It stays `Paused` after a game ends and after the app restarts, until the player resumes it.
- When a game starts, the active download stops, and the item goes back to `Queued`. It continues when the launcher is back. The player does not see a state for this stop, because the launcher is not on the screen.
- The emulator computes the hash while the bytes arrive. After a resume, it first reads the partial file from the drive, and the state is `Verifying` during this read.
- A finished file passes when its size equals the catalog size, and its hash equals the catalog hash when the catalog gives one. With size `0` and no hash, no check of size or hash runs.
- The existing contents check of NSP and XCI files stays for every download.
- A file that fails a check is deleted, and the item is `Failed` with the reason.
- All finished files of an item move into the game files folder and the updates folder in one step, the updates and DLC first.
- A change of the source of an item deletes its partial files, and the download starts from byte 0.
- A title that is not `Installed` does not start.
- "Download and play" and "Play when downloaded" put the item first in the queue and open the existing download dialog. The game starts when the download ends.
- The Finished list keeps the last 50 finished items, and it survives a restart.
- The space check runs before an item enters the queue. It counts the free space, the bytes that the queue still needs, and a spare of 256 MB. An item with an unknown size enters the queue with a warning.

## Testing Decisions

- A good test drives the feature from outside, through the same seam the launcher uses, and checks what the player sees: the titles listed, the bytes on disk, the state, and the error text. It does not check internal calls.
- **Seam 1, the download sources facade.** The host check of the download sources (prior art: the existing host check that runs a RomM source against `tools/romm-mock-server.py` and writes through `tools/ftp-mock-server.py`) gains these cases, each owned by one ticket:
  - #161, with a fake adapter: a refused manifest, two catalogs merged into one list, an adapter error, a hidden secret, and a hash mismatch.
  - #163, with test scripts: each sandbox rule, the instruction limit, the memory limit, each time limit, a stop request, and the HTTP calls against a local test server.
  - #168: the FTP calls and the SMB calls against local test servers.
  - #165: the example catalog against a local HTTP directory listing, with a full download and a resume from an offset.
  - #169, with the RomM mock server or a fake adapter: pause, resume, reorder, a source change, the picked files, the Finished list, and the space check.
- The FTP mock server of today only takes writes. The FTP read test of #168 needs a test server that lists and sends files. The SMB test needs an SMB test server. The SMB test server is not chosen yet.
- **Seam 2, the launcher preview.** The host preview of the launcher (prior art: `tools/launcher/preview.sh`, which draws every screen with sample data) gains the Store, title, Downloads, and space check screens and a Library row in each download state (#166), and the Settings > Downloads screens (#170). A reviewer compares the pictures with the prototypes.
- **catalog-check** has its own test: the example catalog passes, and a broken catalog fails on the named operation.
- On the console: one manual run that downloads a small file from the example catalog, with a screenshot of each new screen attached to the ticket. This run needs #161, #163, #165, #166, #169, and #170. It is the last step of the spec and belongs to no single ticket.

## Out of Scope

- A catalog of any site. The project ships only the example catalog for an HTTP directory listing.
- The `http` adapter and the `sprx` adapter (later releases; tickets #162 and #164 stay in Backlog).
- NFS in the Lua host API.
- Downloads while a game runs.
- Changes to RomM, the save sync, or the covers cache format.
- A limit on the hosts that a catalog reaches, and a signature on a catalog.
- A catalog install from inside the launcher. The player uploads a catalog over FTP.
- A comparison of update version numbers.

## Further Notes

- The contract mirrors the existing `Source` interface, so a later adapter is one more class with no adapter code in the download manager. The file hash is the only field that the interface does not have today.
- The `sprx` adapter would run native code in the emulator process with no isolation. It stays out of release 1 for that reason.
- Tickets under this spec: #161 (registry, manifest, source type, adapter interface, hash check), #163 (Lua adapter, sandbox, and HTTP host calls), #168 (FTP read client and SMB client), #165 (catalog-check and the example catalog), #169 (queue changes), #170 (Settings > Downloads screens), #166 (Store, title page, Downloads screen, and Library). Later: #162 (`http` adapter), #164 (`sprx` adapter).
- Order: #161 first. #163, #169, and #170 need only #161. #165 and #168 need #163. #166 needs #161 and #169.
- Story groups and their tickets: stories 1, 4, 5, 11, 33, 35, 36, 37, 39, 46, 49 are in #161. Stories 41, 44, 45, 47, 48 are in #163. Story 40 is in #163 (HTTP) and #168 (FTP and SMB). Stories 38, 42, 43 are in #165. Stories 13, 20 to 22, 25 to 28, 30, 34 are in #169. Stories 2, 3, 6, 7, 8, 50 are in #170. Stories 9, 10, 12, 14 to 19, 23, 24, 29, 31, 32, 51 are in #166.
- The full draft document is also on the branch `spec/catalog` as `docs/CATALOG-SPEC.md`.

### Decisions that the review added, for the owner to confirm

1. `fetch` in Lua sends the bytes through a download handle, because a game file does not fit in the Lua memory.
2. The host API has `http.head`. A directory listing of `python3 -m http.server` gives no file size, and the example catalog needs the size.
3. The contract has the optional field `identified`. Without it, two games match by name only through their file names.
4. The "kind" filter of the Store has the values game, update, and DLC. "Update" shows the titles that have an offered update file.
5. The "format" filter of the Store is the extension of the game file: NSP or XCI.
6. Triangle on a queued Library row opens the Downloads screen. Cross stays "Play when downloaded".

### Open points for the owner

1. `sources.json` holds each password as plain text, and the FTP server of the console can serve this file to the home network.
2. The hash check needs SHA-256, SHA-1, MD5, and CRC32 code in the console build. It is not yet checked which library gives them there.
3. The SMB library for the PS5 and the SMB test server are not chosen (#168).

## Prototypes

The prototypes follow the Eglantine theme of the launcher: its colour roles, the Montserrat type sizes, the panels, the rows, and the focus highlight. They are pictures for reference, not launcher code. The sample games and covers come from the launcher preview. The pictures are on the branch `spec/catalog` in `docs/catalog-spec/`.

### 1. Store tab

Store tab: one grid of the titles of all sources, search, filters, and the state of each title.

![1-store](catalog-spec/1-store.png)

### 2. Title page

Title page: size, format, title ID, sources, the default source, Download, Get everything, and the add-ons.

![2-title](catalog-spec/2-title.png)

### 3. Download options

Download options: the source of this download, and the space before and after the queue.

![3-download-options](catalog-spec/3-download-options.png)

### 4. Space check

Space check: an item that does not fit is refused, with the numbers.

![4-space-check](catalog-spec/4-space-check.png)

### 5. Downloads

Downloads: the Active, Finished, and Failed tabs, with percent, speed, time left, pause, cancel, and reorder.

![5-downloads](catalog-spec/5-downloads.png)

### 6. Library

Library: only the games on the console and the games in the queue, with their state.

![6-library-states](catalog-spec/6-library-states.png)

### 7. Settings > Downloads

Settings > Downloads: the sources in priority order, the catalog of each, Test, and the last error.

![7-settings-sources](catalog-spec/7-settings-sources.png)




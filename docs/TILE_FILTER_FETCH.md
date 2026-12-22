# Tile filter HTTPS CSV fetch (#204)

Spike 1 gives the resident tile filter ELF one HTTPS client that fetches the owner's
public Google Sheet CSV export URL and parses a validated matrix. Nothing consumes the
matrix and nothing writes live visibility data until this spike passes on the console.

## Client and CA choice

- **HTTP/TLS client:** PacBrew v0.40.2 **libcurl 8.18.0** with **OpenSSL 3.5.2** and
  libpsl, linked with `PACBREW_PACKAGES += libcurl` and `APP_WRAP_SYMBOLS += fcntl`.
  The client uses `headless/update_check/console_curl.c` for the console resolver,
  `fcntl` wrapper, non-blocking sockets, `gmtime_r` and the CA path. The app update
  check already uses this stack on the console.
- **Rejected alternative:** `sceHttp`/`sceSsl` (the `UPDATE_CHECK_USE_SCEHTTP` path).
  `headless/update_check/console_curl.h` and `headless/update_check/update_check.h`
  record that `sceSsl` rejects public certificates once an app is elevated, and the
  fetch fails with `0x8095f00c` on public sites there.
- **CA source:** the console certificate list through
  `console_curl_ca_file()`: `/system/common/cert/CA_LIST.cer` when it is readable, else
  `/<sandbox word>/common/cert/CA_LIST.cer`. No bundled CA fallback exists. The path is
  recorded as `ca_source` in every log line.
- **TLS verification:** `CURLOPT_SSL_VERIFYPEER = 1L` and
  `CURLOPT_SSL_VERIFYHOST = 2L` are fixed. No field, switch, flag or fallback turns
  either check off. `CURLOPT_PROTOCOLS_STR` and `CURLOPT_REDIR_PROTOCOLS_STR` are both
  `"https"`, and `CURLOPT_FOLLOWLOCATION` is `0L`.

The network stack is unverified on firmware 11.20 until the owner runs the console
cases below. This file records the choice because this tree has no `docs/adr/` directory.

## Switch

Every new behavior is off by default behind `EDEN_TILE_FILTER_FETCH`. The resident ELF
reads it once at start in `SheetPs5Config`; the copied `SheetConfig` holds the value.
Values `nullptr`, empty and `0` are off; any other value (`1`, `true`, `yes`, `on`) is on.
The switch is turned on only for the console spike.

| Switch | Meaning |
|---|---|
| `EDEN_TILE_FILTER_FETCH` | Set to `1` to allow the fetch. Unset, empty or `0` is off. |
| `EDEN_TILE_FILTER_SHEET_ID`, `EDEN_TILE_FILTER_GID` | The sheet id and the tab gid of the pinned URL. |
| `EDEN_TILE_FILTER_SHEET_ENDPOINT` | Unset or empty: the export URL. `gviz`: the gviz URL (issue #249). Any other value: `fetch`, `sync` and `watch` refuse and exit 2. |

`fetch`, `sync` and `watch` read `EDEN_TILE_FILTER_SHEET_ENDPOINT` once at start, next to the
sheet id and gid, in `main.cpp`. `autoload` does not fetch, so it does not read the switch.
The gviz endpoint exists because the export answers `307` to a `*.googleusercontent.com` host,
and the console resolver answered `0.0.0.0` for that host (issue #249). The gviz endpoint
answers `200` with no redirect. Its CSV quotes every field, and `VisibilityMatrix::Parse`
reads it to the same matrix as the export.

## URL and redirect policy

- The initial URL must be the pinned export shape:
  `https://docs.google.com/spreadsheets/d/<sheet-id>/export?format=csv&gid=<gid>`, or, with
  `EDEN_TILE_FILTER_SHEET_ENDPOINT=gviz`, the pinned gviz shape:
  `https://docs.google.com/spreadsheets/d/<sheet-id>/gviz/tq?tqx=out:csv&gid=<gid>`. Both
  shapes use the same host allowlist, the same TLS rules and the same redirect policy.
  `<sheet-id>` is `[A-Za-z0-9_-]{1,128}`; `<gid>` is digits, at most 15 characters. The
  code never falls back to the first tab.
- Redirects are checked by hand in `SheetClient`. Each `Location` must be an absolute
  HTTPS URL or an absolute path. The host must be `google.com`, `googleusercontent.com`
  or a subdomain of one of them. Userinfo, other ports, other schemes, scheme-relative
  URLs (`//host`), relative paths and non-Google hosts are rejected.
- The fixed redirect limit is `kMaxRedirects = 3` (at most 4 requests total).

## Deadlines, sizes and parsing limits

- Connect deadline: `kConnectTimeoutMs = 5000` ms (`CURLOPT_CONNECTTIMEOUT_MS`), capped
  by the time left for the whole fetch.
- Total deadline: `kTotalTimeoutMs = 15000` ms across redirect hops. Each request gets the
  remaining milliseconds as `CURLOPT_TIMEOUT_MS`, and the monotonic check rejects a fetch
  whose redirect chain runs past the deadline.
- Response size: `kMaxResponseBytes = 262144` bytes (256 KiB), enforced in the write
  callback and rechecked before parsing. `CURLOPT_MAXFILESIZE_LARGE` is also set.
- Matrix limits: at most 2000 game rows, 64 columns (metadata and user columns together)
  and 256 bytes per decoded field.

## Sheet contract

The fetch hands the response body to `VisibilityMatrix::Parse` in
`headless/visibility_matrix.h`, the only sheet parser. The full contract is in
`docs/VISIBILITY-MATRIX.md`. The fetch relies on these rules:

- The first row has the four metadata columns `schema_version`, `revision`, `game_key` and
  `system_or_core`, in any order. The owner's sheet has no `rom_locator` column. A header that
  still has one fails as `malformed_header`.
- One or more user columns follow. Each is `user:<local-user-id>` or
  `<display name> | <local-user-id>`.
- Every data row has the same field count. No cell is blank. Every matrix cell is `1` or `0`.
- The last record may end without a final line break, as Google Sheets exports it.
- The parser rejects the whole document on any error. It returns no matrix.
- The fetch takes the body only when the transport reports a complete transfer
  (`TransportCode::Ok`).
- The fetch returns the parsed matrix. The revision rules of `VisibilityMatrix::Activate`
  apply when the resident ELF consumes it. The resident ELF does not consume it yet.

The parser rejects, as a whole:

- empty input, an HTML/XML page, invalid UTF-8, a NUL byte, an unterminated quote, wrong
  field counts, blank rows or blank cells, duplicate user columns, duplicate game keys;
- a bad header (including `rom_locator`), missing metadata or user columns, an unsupported
  `schema_version`, no game rows, a malformed user column, or a `revision` that is not a
  positive integer or that differs between rows;
- a cell other than `1` or `0`, and a formula cell (one that starts with `=` or `#`, or with
  `Err:`);
- oversize input, fields, rows and columns.

The parser returns a `VisibilityMatrix::Matrix` in memory. No code writes `app.db`,
`tbl_iconinfo` or any live visibility data.

## Failures, logging and recovery

`TILE_FILTER_FETCH` is the log prefix. Every line records `ts`, `elf_sha256`,
`ca_source`, `event`, `error`, `status`, `attempt`, `retry_after_ms`, `detail`, `bytes`
and `validation` in that fixed order. The schema is append-only: never rename, remove or
reorder an existing field; add new fields after `validation`. `bytes` is the response body
size. `validation` is `ok` for a parsed matrix, the CSV error name for `csv_invalid`, and
`not_run` when the body was not checked. Values are printable ASCII without spaces,
control characters or line breaks.

A transport failure (any `network_lost`, TLS or CA error that libcurl reports) appends three
more fields after `validation` (issue #249). Other lines do not have them.

- `peer`: the address that libcurl opened a socket for, as `ip:port`, or `[ipv6]:port`.
  The value is `-` when no socket was opened, for example after a resolver failure.
- `os_errno`: `CURLINFO_OS_ERRNO`, the errno of the failed `connect()` (or of `socket()`).
  The value `0` means that libcurl recorded no errno.
- `curl_error`: the libcurl error buffer text, with spaces as `_`. When the buffer is empty,
  the value is `curl_easy_strerror()` of the result code.

Read a `detail=connect` line as follows:

1. `peer=127.0.0.1:443` or `peer=0.0.0.0:443`: the resolver returned no real address. Check
   the console DNS (a blocking DNS returns a sinkhole address).
2. `peer` is a public address and `os_errno=61` (`ECONNREFUSED`): something on the path refuses
   port 443.
3. `os_errno=51` (`ENETUNREACH`) or `os_errno=65` (`EHOSTUNREACH`): no route from the payload
   process.
4. `os_errno=1` (`EPERM`) or `os_errno=13` (`EACCES`): the console refuses the socket for this
   process.
5. Port other than `443`: the `getaddrinfo` shim lost the service port.

Distinct logged failures (`error=`):

- `ca_missing`: CA file missing/unreadable or OpenSSL cannot load it (`SslCacertBadfile`).
- `ca_outdated`: issuer/self-signed/untrusted CA verify codes (2, 13, 14, 18, 19, 20,
  21, 24, 27).
- `clock_invalid`: wall clock outside `[2025-01-01T00:00:00Z, 2100-01-01T00:00:00Z)`, or
  a certificate verify code for not-yet-valid/expired (9, 10).
- `tls_failure`: other TLS/SSL errors, including hostname mismatch (verify code 62).
- `sharing_revoked`: HTTP 403 or 404.
- `throttled`: HTTP 429 or 503. `Retry-After` delta-seconds is parsed and capped; other
  failures apply exponential backoff from 1000 ms up to 300000 ms.
- `network_lost`: resolver, connect, send, receive or timeout transport failures.
- Also: `deadline_exceeded`, `response_too_large`, `redirect_rejected`, `redirect_limit`,
  `http_status`, `csv_invalid` (with the matrix error name in `detail`), `busy`,
  `invalid_url`, `disabled`.

A caller can pass the validators of its cached document to `SheetClient::Fetch` (issue #240). The
request then carries `If-None-Match` and `If-Modified-Since`, and a 304 answer returns
`not_modified` with `event=not_modified` and `error=none`. Without validators a 304 stays
`http_status`. A fresh outcome also carries the validated body, `ETag` and `Last-Modified`, and a
throttled outcome carries the raw `Retry-After` header.

`SheetPoller` waits 60000 ms ±10% jitter between polls, allows one request at a time and
refuses a re-entrant poll with `busy`. After a successful poll that follows a failure it
logs `event=recovered`; failed polls keep the last validated matrix and never clear it.
After `kMaxThrottleRetries = 4` consecutive throttled polls the delay returns to the
normal poll interval. Each poll sends one request, so there is no unbounded retry loop.
The client holds one `SheetConfig`, one `VisibilityMatrix::Matrix` and fixed-size counters; repeated
polls allocate no growing history.

## Resident ELF integration

The resident ELF calls once at start:

1. `Eden::TileFilter::ElfHashFile(path, hash)` for the ELF SHA-256.
2. `Eden::TileFilter::SheetPs5Config(endpoint, spreadsheet_id, gid, hash)` to read
   `EDEN_TILE_FILTER_FETCH` and `console_curl_ca_file()`.
3. `Eden::TileFilter::SheetPs5Runtime(config, log_sink)` and a `SheetPoller`.
4. `poller.Poll(jitter)` on the poll schedule, sleeping for `next_delay_ms` outside the
   call. The matrix stays inside `poller.LastMatrix()` and is not consumed yet.

### Fetch mode (#229)

`EDEN_TILE_FILTER=fetch` runs one fetch of the pinned export URL, logs the result and
exits. It needs `EDEN_TILE_FILTER_FETCH=1`, `EDEN_TILE_FILTER_SHEET_ID` and
`EDEN_TILE_FILTER_GID`. Without `EDEN_TILE_FILTER_FETCH`, it logs `event=skipped` and
exits 1. It never opens
`app.db`. The ELF path comes from `argv[0]`. Exit 0 means a validated matrix.

The Makefile links `sheet_ps5.cpp`, `self_update_sha256.c` and `console_curl.c` with the
PacBrew `libcurl.a` and `libpsl.a`, then with `libssl.a`, `libcrypto.a`, `libzstd.a` and
`libz.a`. The libc names of `console_curl.c` get a `console_curl_` prefix, and `fcntl` goes
through `__wrap_fcntl` in that object only. `ZSTD_trace_*` keep their names. The release
workflow builds the ELF through `tools/build-tile-filter.sh`, and `check_package.py` asserts
the `TILE_FILTER_FETCH` and `CA_LIST.cer` strings in the packaged ELF.

The host test is `python3 -B tools/check-sheet-fetch.py`. The release workflow runs it
in both the build job and the host-tests job, and `tools/build-headless-host.sh` runs it
for `make test`.

## Console evidence still open (Partial #204)

These firmware 11.20 cases need the owner's console run. For every case record the ELF
SHA-256 (also on every log line as `elf_sha256`), `ca_source`, and the `ts` Unix-second
timestamps; record the gate result and the log lines. No console run has happened yet.

1. Enabled poll of the valid export URL returns 200 and parses a valid matrix; log
   `event=fetched`, `error=none`.
2. Missing/unreadable CA file (move the CA file or make its path unreadable, then
   restore it): log `error=ca_missing` and no request.
3. Outdated CA bundle (put an old certificate list at the CA path temporarily, then
   restore it): log `error=ca_outdated`.
4. Invalid clock (set the console clock before 2025-01-01 or after 2100, then restore
   it): log `error=clock_invalid`.
5. TLS failure (for example a captive portal or an interception certificate that fails
   verification): log `error=tls_failure`.
6. Revoked sharing (remove public sharing or use a wrong GID): HTTP 403 or 404, log
   `error=sharing_revoked` with `status=403` or `status=404`.
7. Throttling (observe or induce HTTP 429 or 503 on the export URL): log
   `error=throttled` with `status=429` or `status=503`, `retry_after_ms`, and the
   backoff delay in subsequent polls.
8. Network loss (turn the console network off): log `error=network_lost`.
9. Recovery after the network returns: log `event=recovered` after the failure, then a
   later `event=fetched`; the last matrix is retained through the outage.
10. Repeated polling for several intervals: one request at a time, 60 s ±10% jitter,
    no crash and no unbounded retry.
11. Redirect handling: HTTPS Google host only, at most 3 redirects; a non-Google or HTTP
    redirect logs `error=redirect_rejected`; a fourth redirect logs `error=redirect_limit`.
12. Bounds: response over 256 KiB logs `error=response_too_large`; connect over 5 s or
    total over 15 s logs the timeout (`error=network_lost` or `error=deadline_exceeded`).
13. Owner export: the owner's real sheet, fetched by the resident ELF, logs `event=fetched`
    and `error=none`. The host check feeds only an owner-shaped body, not the real export.

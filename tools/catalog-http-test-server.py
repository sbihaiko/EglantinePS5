#!/usr/bin/env python3
# EglantinePS5 - A local catalog service for the http catalog adapter (#162).
# Copyright (C) 2026 BlackBearReloaded
# SPDX-License-Identifier: GPL-3.0-or-later
"""catalog-http-test-server.py <port file>

For tools/check-remote.py: a catalog service that answers contract v1 over HTTP on 127.0.0.1 and
writes its port to <port file>. The first path segment picks the mode:

- /ok/list, /ok/cover, /ok/fetch: JSON, a PNG, and bytes that honor Range (206).
- /whole/fetch: the same bytes as a whole file (200), even for a Range request.
- /slow/list: the JSON one byte every 100 ms, so a short time limit ends it.
- /stall/fetch: 3000 bytes of the file, then nothing.
- /auth/*: 401 with the password it received, in its error text.
"""

import base64
import binascii
import hashlib
import http.server
import json
import re
import sys
import time
import urllib.parse


def pattern(file_id, size):
    return bytes(((i * 7 + file_id) & 0xFF) for i in range(size))


FILE = pattern(3, 7000)
PICTURE = b"\x89PNG\r\n\x1a\ncatalog-test-cover"
GAME = {
    "id": "g1",
    "name": "HTTP Game",
    "title_id": "0100000000010000",
    "ids": {"igdb": "1234"},
    "identified": True,
    "cover": "c-1",
    "files": [{
        "id": "f1",
        "name": "HTTP Game [0100000000010000][v0].nsp",
        "size": len(FILE),
        "kind": "game",
        "hash": {"sha256": hashlib.sha256(FILE).hexdigest()},
    }],
}
MODES = ("ok", "whole", "slow", "stall", "auth")


def password_of(authorization):
    if not authorization.startswith("Basic "):
        return ""
    try:
        decoded = base64.b64decode(authorization[6:]).decode("utf-8", "replace")
    except (binascii.Error, ValueError):
        return ""
    return decoded.partition(":")[2]


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def send_bytes(self, status, body, content_type="application/octet-stream", headers=None):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        for name, value in (headers or {}).items():
            self.send_header(name, value)
        self.end_headers()
        self.wfile.write(body)

    def send_json(self, status, value):
        self.send_bytes(status, json.dumps(value).encode(), "application/json")

    def send_slowly(self, body):
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        try:
            for byte in body:
                self.wfile.write(bytes([byte]))
                self.wfile.flush()
                time.sleep(0.1)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def send_stalled(self):
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(len(FILE)))
        self.end_headers()
        try:
            self.wfile.write(FILE[:3000])
            self.wfile.flush()
            time.sleep(60)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def send_file(self, honor_range):
        match = re.match(r"bytes=(\d+)-$", self.headers.get("Range", ""))
        if honor_range and match:
            start = int(match.group(1))
            if start >= len(FILE):
                self.send_bytes(416, b"", headers={"Content-Range": "bytes */%d" % len(FILE)})
                return
            self.send_bytes(206, FILE[start:], headers={
                "Content-Range": "bytes %d-%d/%d" % (start, len(FILE) - 1, len(FILE)),
            })
            return
        self.send_bytes(200, FILE)

    def do_GET(self):
        parts = urllib.parse.urlsplit(self.path)
        segments = [segment for segment in parts.path.split("/") if segment]
        query = urllib.parse.parse_qs(parts.query)
        if len(segments) != 2 or segments[0] not in MODES:
            self.send_bytes(404, b"not found", "text/plain")
            return
        mode, operation = segments
        if mode == "auth":
            self.send_json(401, {"error": "rejected password " + password_of(self.headers.get("Authorization", ""))})
            return
        if operation == "list":
            body = json.dumps([GAME]).encode()
            if mode == "slow":
                self.send_slowly(body)
            else:
                self.send_bytes(200, body, "application/json")
            return
        if query.get("game") != ["g1"]:
            self.send_bytes(404, b"unknown game", "text/plain")
            return
        if operation == "cover":
            self.send_bytes(200, PICTURE, "image/png")
            return
        if operation == "fetch" and query.get("file") == ["f1"]:
            if mode == "stall":
                self.send_stalled()
            else:
                self.send_file(honor_range=mode == "ok")
            return
        self.send_bytes(404, b"not found", "text/plain")


def main():
    port_file = sys.argv[1]
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server.daemon_threads = True
    with open(port_file, "w") as out:
        out.write(str(server.server_port))
    try:
        server.serve_forever()
    finally:
        server.server_close()


if __name__ == "__main__":
    main()

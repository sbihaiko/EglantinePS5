#!/usr/bin/env python3
# EglantinePS5 - A local HTTP test server for the lua catalog adapter (#163).
# Copyright (C) 2026 BlackBearReloaded
# SPDX-License-Identifier: GPL-3.0-or-later
"""catalog-test-server.py <port file> [<folder> [<chunk delay ms>]]

For tools/check-remote.py: the HTTP answers headless/remote_check.cpp needs and a real server
does not show on demand. Serves on 127.0.0.1 and a free port it writes to <port file>:

- /body: a small JSON answer with a game name, size and sha256 of /file's bytes.
- /cover: a small PNG.
- /file: a 7000-byte pattern that honors Range (206).
- /whole: the same kind of pattern that ignores Range and sends the whole file (200).
- /headers: echoes Accept, X-Test and X-Second as text.
- /head: a HEAD answer with Content-Length 12345 (also GET, same length).
- /delay: waits 300 ms, then answers "slow body".
- /big: sends 33 MB, more than the Lua memory limit.
- /stall: sends 64 KB of a 200 KB file, then nothing.
- /never: sends headers for a 200 KB file, then nothing.
- /slow: sends a few bytes every 100 ms, so not stopped and not resumable.

With <folder>, serves a directory listing like python3 -m http.server and serves each file in
that folder with HEAD, GET and Range (206), for the example catalog (#165). The optional
<chunk delay ms> pauses that long after each 64 KiB block, so a download can stop in the middle.
"""

import hashlib
import html
import http.server
import os
import re
import sys
import time
import urllib.parse


def pattern(file_id, size):
    return bytes(((i * 7 + file_id) & 0xFF) for i in range(size))


FILE = pattern(3, 7000)
WHOLE = pattern(4, 7000)
COVER = b"\x89PNG\r\n\x1a\ncatalog-test-cover"


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def send_body(self, status, body, content_type="application/octet-stream", headers=None):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        for name, value in (headers or {}).items():
            self.send_header(name, value)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def do_HEAD(self):
        if self.path == "/head":
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", "12345")
            self.end_headers()
            return
        self.send_body(404, b"")

    def do_GET(self):
        path = self.path.split("?", 1)[0]
        if path == "/body":
            body = ('{"name":"Test Game","size":%d,"hash":"%s"}' %
                    (len(FILE), hashlib.sha256(FILE).hexdigest())).encode()
            self.send_body(200, body, "application/json")
            return
        if path == "/text":
            self.send_body(200, b"hello body", "text/plain")
            return
        if path == "/cover":
            self.send_body(200, COVER, "image/png")
            return
        if path == "/file":
            match = re.match(r"bytes=(\d+)-$", self.headers.get("Range", ""))
            if match:
                start = int(match.group(1))
                if start < len(FILE):
                    part = FILE[start:]
                    self.send_body(206, part, headers={
                        "Content-Range": "bytes %d-%d/%d" % (start, len(FILE) - 1, len(FILE)),
                    })
                    return
                self.send_response(416)
                self.send_header("Content-Range", "bytes */%d" % len(FILE))
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            self.send_body(200, FILE)
            return
        if path == "/whole":
            self.send_body(200, WHOLE)
            return
        if path == "/headers":
            body = ("accept=%s;x-test=%s;x-second=%s" % (
                self.headers.get("Accept", ""), self.headers.get("X-Test", ""),
                self.headers.get("X-Second", ""))).encode()
            self.send_body(200, body, "text/plain")
            return
        if path == "/delay":
            time.sleep(0.3)
            self.send_body(200, b"slow body", "text/plain")
            return
        if path == "/big":
            total = 33 * 1024 * 1024
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(total))
            self.end_headers()
            block = b"\0" * 65536
            try:
                for _ in range(total // len(block)):
                    self.wfile.write(block)
                    self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError):
                pass
            return
        if path in ("/stall", "/never", "/slow"):
            total = 200000
            prefix = pattern(6, 65536) if path == "/stall" else b""
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(total))
            self.end_headers()
            try:
                if prefix:
                    self.wfile.write(prefix)
                    self.wfile.flush()
                if path == "/slow":
                    block = pattern(7, 1024)
                    for _ in range(60):
                        self.wfile.write(block)
                        self.wfile.flush()
                        time.sleep(0.1)
                else:
                    time.sleep(60)
            except (BrokenPipeError, ConnectionResetError):
                pass
            return
        self.send_body(404, b"not found", "text/plain")


class DirectoryHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    directory = ""
    chunk_delay = 0.0

    def log_message(self, *args):
        pass

    def send_body(self, status, body, content_type, head_only, headers=None):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        for name, value in (headers or {}).items():
            self.send_header(name, value)
        self.end_headers()
        if not head_only:
            self.wfile.write(body)

    def listing(self):
        links = []
        for name in sorted(os.listdir(self.directory)):
            if not os.path.isfile(os.path.join(self.directory, name)):
                continue
            quoted = urllib.parse.quote(name)
            links.append('<li><a href="%s">%s</a></li>' % (quoted, html.escape(name)))
        return ("<!DOCTYPE html><html><body><ul>%s</ul></body></html>" % "".join(links)).encode()

    def target(self):
        rel = urllib.parse.unquote(self.path.split("?", 1)[0]).lstrip("/")
        if not rel:
            return None
        base = os.path.realpath(self.directory)
        path = os.path.realpath(os.path.join(base, rel))
        if os.path.commonpath([base, path]) != base or not os.path.isfile(path):
            return None
        return path

    def serve(self, head_only):
        target = self.target()
        if target is None and self.path.split("?", 1)[0] == "/":
            self.send_body(200, self.listing(), "text/html; charset=utf-8", head_only)
            return
        if target is None:
            self.send_body(404, b"not found", "text/plain", head_only)
            return
        size = os.path.getsize(target)
        start = 0
        status = 200
        headers = {}
        match = re.match(r"bytes=(\d+)-$", self.headers.get("Range", ""))
        if match:
            start = int(match.group(1))
            if start >= size:
                self.send_response(416)
                self.send_header("Content-Range", "bytes */%d" % size)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            status = 206
            headers["Content-Range"] = "bytes %d-%d/%d" % (start, size - 1, size)
        self.send_response(status)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(size - start))
        for name, value in headers.items():
            self.send_header(name, value)
        self.end_headers()
        if head_only:
            return
        try:
            with open(target, "rb") as handle:
                handle.seek(start)
                while True:
                    block = handle.read(65536)
                    if not block:
                        break
                    self.wfile.write(block)
                    self.wfile.flush()
                    if self.chunk_delay:
                        time.sleep(self.chunk_delay)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def do_HEAD(self):
        self.serve(True)

    def do_GET(self):
        self.serve(False)


def main():
    port_file = sys.argv[1]
    if len(sys.argv) > 2:
        DirectoryHandler.directory = os.path.abspath(sys.argv[2])
        if len(sys.argv) > 3:
            DirectoryHandler.chunk_delay = float(sys.argv[3]) / 1000.0
        handler = DirectoryHandler
    else:
        handler = Handler
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
    server.daemon_threads = True
    with open(port_file, "w") as out:
        out.write(str(server.server_port))
    try:
        server.serve_forever()
    finally:
        server.server_close()


if __name__ == "__main__":
    main()

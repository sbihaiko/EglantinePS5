#!/usr/bin/env python3
# EglantinePS5 - A small FTP server that lists and sends files, for tools/check-remote.py (#168).
# Copyright (C) 2026 BlackBearReloaded
# SPDX-License-Identifier: GPL-3.0-or-later
"""ftp-source-mock-server.py <port file>

For the ftp.list and ftp.read host calls (headless/remote/ftp_read.cpp). Serves on 127.0.0.1 and a
free port it writes to <port file>. Only reader / reader-pass signs in; another password gets 530.
Commands: USER, PASS, TYPE, PASV, SIZE, REST, RETR, LIST and QUIT. Paths are absolute.

- /games: Alpha Game.nsp (7000 bytes), Beta.xci (300 bytes) and Saves (a folder).
- /big.bin: 33 MB, more than the Lua memory limit.
- /stall.bin: the transfer opens and no byte comes until the client closes the data connection.
- /halfstall.bin: the transfer sends 4096 bytes, then no byte comes until the client closes.

A file's byte i is (i * 7 + id) & 0xFF, the pattern of remote_check.cpp.
"""

import posixpath
import socket
import sys
import threading

LOGIN = ("reader", "reader-pass")
CHUNK = 65536
FILES = {
    "/games/Alpha Game.nsp": (5, 7000),
    "/games/Beta.xci": (6, 300),
    "/big.bin": (7, 33 * 1024 * 1024),
    "/stall.bin": (8, 200000),
    "/halfstall.bin": (9, 200000),
}
LISTINGS = {
    "/": [("-", 33 * 1024 * 1024, "big.bin"), ("-", 200000, "stall.bin"), ("d", 4096, "games")],
    "/games": [("-", 7000, "Alpha Game.nsp"), ("-", 300, "Beta.xci"), ("d", 4096, "Saves")],
}


def pattern(file_id, start, end):
    period = bytes(((i * 7 + file_id) & 0xFF) for i in range(256))
    first = start - start % 256
    repeat = (end - first) // 256 + 2
    return (period * repeat)[start - first:end - first]


def normalize(argument):
    return posixpath.normpath("/" + argument.strip().lstrip("/"))


def listing_line(kind, size, name):
    perms = "drwxr-xr-x" if kind == "d" else "-rw-r--r--"
    return f"{perms} 1 ftp ftp {size:>12} Dec 15 12:00 {name}"


def session(control):
    reader = control.makefile("rb")

    def say(line):
        control.sendall((line + "\r\n").encode())

    say("220 EglantinePS5 FTP source mock")
    user = None
    logged = False
    passive = None
    rest = 0
    for raw in reader:
        line = raw.decode(errors="replace").rstrip("\r\n")
        command, _, argument = line.partition(" ")
        command = command.upper()
        if command == "QUIT":
            say("221 Bye")
            break
        if command == "USER":
            user = argument
            say("331 Password required")
            continue
        if command == "PASS":
            if (user, argument) == LOGIN:
                logged = True
                say("230 Logged in")
            else:
                say("530 Login incorrect")
            continue
        if not logged:
            say("530 Please login")
            continue
        if command == "TYPE":
            say("200 Type set")
        elif command == "PASV":
            if passive is not None:
                passive.close()
            passive = socket.socket()
            passive.bind(("127.0.0.1", 0))
            passive.listen(1)
            port = passive.getsockname()[1]
            say(f"227 Entering Passive Mode (127,0,0,1,{port // 256},{port % 256})")
        elif command == "SIZE":
            path = normalize(argument)
            say(f"213 {FILES[path][1]}" if path in FILES else "550 No such file")
        elif command == "REST":
            rest = int(argument) if argument.isdigit() else 0
            say(f"350 Restarting at {rest}")
        elif command == "LIST" or command == "RETR":
            path = normalize(argument or "/")
            known = path in LISTINGS if command == "LIST" else path in FILES
            if not known:
                say("550 No such file or folder")
                continue
            if passive is None:
                say("425 Use PASV first")
                continue
            listener, passive = passive, None
            say("150 Opening data connection")
            data, _ = listener.accept()
            listener.close()
            try:
                if command == "LIST":
                    for kind, size, name in LISTINGS[path]:
                        data.sendall((listing_line(kind, size, name) + "\r\n").encode())
                elif path == "/stall.bin":
                    data.recv(1)
                else:
                    file_id, size = FILES[path]
                    end = 4096 if path == "/halfstall.bin" else size
                    for position in range(rest, end, CHUNK):
                        data.sendall(pattern(file_id, position, min(position + CHUNK, end)))
                    if path == "/halfstall.bin":
                        data.recv(1)
            except OSError:
                pass
            finally:
                data.close()
                rest = 0
            say("226 Transfer complete")
        else:
            say("502 Not implemented")


def main():
    listener = socket.socket()
    listener.bind(("127.0.0.1", 0))
    listener.listen(16)
    with open(sys.argv[1], "w") as port_file:
        port_file.write(str(listener.getsockname()[1]))
    while True:
        control, _ = listener.accept()
        threading.Thread(target=session, args=(control,), daemon=True).start()


if __name__ == "__main__":
    main()

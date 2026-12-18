#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Keeps docs/game-config in step with the console's per-game switch files.

  tools/game-config-sync.py [HOST] [--port 2121]          console -> docs/game-config
  tools/game-config-sync.py [HOST] --push [--port 2121]   docs/game-config -> console
  tools/game-config-sync.py [HOST] --check                exit 1 when a file differs

The console folder is /data/eglantineps5/config/games (docs/GAME-ENV-FILE.md). Each game's file
is <TITLE_ID>.env.

Pull (the default) reads every .env file in the console folder and writes it into
docs/game-config: a file that is new or different is written; a file with the same bytes is left
alone. A file in docs/game-config that the console does not have stays where it is: it is a
recommendation that is not applied on the console yet.

Push sends every .env file of docs/game-config that the console does not have with the same
bytes.

--check writes nothing; it prints the files that differ and exits 1. HOST defaults to the
PS5_HOST variable when it is set.
"""
import argparse
import ftplib
import io
import os
import pathlib
import sys

REMOTE = '/data/eglantineps5/config/games'
LOCAL = pathlib.Path(__file__).resolve().parents[1] / 'docs/game-config'


def connect(host, port):
    client = ftplib.FTP()
    client.connect(host, port, timeout=60)
    client.login()
    return client


def remote_files(client):
    """Returns {name: bytes} of the .env files in the console folder."""
    previous = client.pwd()
    client.cwd(REMOTE)
    try:
        names = [name for name, facts in client.mlsd()
                 if facts.get('type') == 'file' and name.endswith('.env')]
    finally:
        client.cwd(previous)
    files = {}
    for name in sorted(names):
        data = bytearray()
        client.retrbinary(f'RETR {REMOTE}/{name}', data.extend)
        files[name] = bytes(data)
    return files


def local_files():
    return {path.name: path.read_bytes()
            for path in sorted(LOCAL.glob('*.env')) if path.is_file()}


def store(client, name, data):
    client.storbinary(f'STOR {REMOTE}/{name}', io.BytesIO(data))


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('host', nargs='?', default=os.environ.get('PS5_HOST'),
                        help='console address (default: $PS5_HOST)')
    parser.add_argument('--port', type=int, default=2121)
    parser.add_argument('--push', action='store_true', help='send docs/game-config to the console')
    parser.add_argument('--check', action='store_true', help='write nothing; exit 1 when a file differs')
    args = parser.parse_args()
    if not args.host:
        parser.error('no HOST and PS5_HOST is not set')

    client = connect(args.host, args.port)
    try:
        remote = remote_files(client)
        local = local_files()
        differ = []
        if args.push:
            for name in sorted(local):
                if remote.get(name) != local[name]:
                    if not args.check:
                        store(client, name, local[name])
                        print(f'pushed {name}')
                    differ.append(name)
        else:
            for name in sorted(remote):
                if local.get(name) != remote[name]:
                    if not args.check:
                        LOCAL.mkdir(parents=True, exist_ok=True)
                        (LOCAL / name).write_bytes(remote[name])
                        print(f'pulled {name}')
                    differ.append(name)
        if args.check and differ:
            for name in differ:
                print(f'differs {name}')
            return 1
        if not differ:
            print('in step')
        return 0
    finally:
        try:
            client.quit()
        except Exception:
            client.close()


if __name__ == '__main__':
    sys.exit(main())

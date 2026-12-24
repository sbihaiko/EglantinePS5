#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Autoload rollout of the tile filter payload (spec #195, issues #216 and #252).

Edits local copies of the console's autoload.txt and env.txt. It never connects to the console:
the owner pulls both files over FTP, runs this tool and pushes them back.

  enable   adds the payload line to autoload.txt and writes the autoload switches into env.txt:
           EDEN_TILE_FILTER=autoload, EDEN_VISIBILITY_AUTOLOAD=1 and EDEN_VISIBILITY_APPLY=1.
  disable  removes the payload line from autoload.txt and writes EDEN_VISIBILITY_AUTOLOAD=0.
           EDEN_VISIBILITY_APPLY stays as it is.

enable --watch also writes EDEN_VISIBILITY_AUTOLOAD_WATCH=1: the start runs watch mode instead of one
apply-once. enable --no-watch writes EDEN_VISIBILITY_AUTOLOAD_WATCH=0. Without either, the switch stays.

--check writes nothing and exits 1 when a file would change.
"""

import argparse
import os
import sys
import tempfile

DEFAULT_ELF = "tile-filter.elf"
DEFAULT_BEFORE = "orbit_store.elf"
ENABLE_SWITCHES = (
    ("EDEN_TILE_FILTER", "autoload"),
    ("EDEN_VISIBILITY_AUTOLOAD", "1"),
    ("EDEN_VISIBILITY_APPLY", "1"),
)
RETRIES_SWITCH = "EDEN_VISIBILITY_AUTOLOAD_RETRIES"
WATCH_SWITCH = "EDEN_VISIBILITY_AUTOLOAD_WATCH"
# A measurement run leaves these in env.txt; the rollout removes them so the console starts unmeasured.
MEASURE_SWITCHES = ("EDEN_VISIBILITY_MEASURE", "EDEN_VISIBILITY_MEASURE_CASE",
                    "EDEN_VISIBILITY_MEASURE_DELAY_S", "EDEN_VISIBILITY_MEASURE_DETACH")
MAX_RETRIES = 10
# apply-once needs these files. The tool reports each one that the env file does not set.
INPUT_SWITCHES = ("EDEN_VISIBILITY_CATALOG", "EDEN_VISIBILITY_MATRIX_FILE", "EDEN_VISIBILITY_CSV")
# watch mode fetches the sheet instead of reading the matrix file.
WATCH_INPUT_SWITCHES = ("EDEN_VISIBILITY_CATALOG", "EDEN_VISIBILITY_CSV", "EDEN_TILE_FILTER_FETCH",
                        "EDEN_TILE_FILTER_SHEET_ID", "EDEN_TILE_FILTER_GID")


def split_lines(text):
    """Returns the lines without endings, the line ending and whether the text ends with one."""
    newline = "\r\n" if "\r\n" in text else "\n"
    trailing = text.endswith("\n") or text == ""
    lines = text.splitlines()
    return lines, newline, trailing


def join_lines(lines, newline, trailing):
    if not lines:
        return ""
    return newline.join(lines) + (newline if trailing else "")


def entry_of(line):
    """The payload name of one autoload.txt line, without a trailing comment."""
    return line.split("#", 1)[0].strip()


def add_autoload_line(text, elf, before):
    lines, newline, trailing = split_lines(text)
    if any(entry_of(line) == elf for line in lines):
        return text
    position = len(lines)
    for index, line in enumerate(lines):
        if entry_of(line) == before:
            position = index
            break
    lines.insert(position, elf)
    return join_lines(lines, newline, trailing)


def remove_autoload_line(text, elf):
    lines, newline, trailing = split_lines(text)
    kept = [line for line in lines if entry_of(line) != elf]
    if len(kept) == len(lines):
        return text
    return join_lines(kept, newline, trailing)


def env_name(line):
    if not line or line.startswith("#") or "=" not in line:
        return None
    name = line.split("=", 1)[0]
    return name or None


def set_env(text, switches):
    """Sets each NAME=VALUE. Every line of that name takes the value; a missing name is appended."""
    lines, newline, trailing = split_lines(text)
    for name, value in switches:
        found = False
        for index, line in enumerate(lines):
            if env_name(line) == name:
                lines[index] = f"{name}={value}"
                found = True
        if not found:
            lines.append(f"{name}={value}")
    return join_lines(lines, newline, trailing)


def remove_env(text, names):
    lines, newline, trailing = split_lines(text)
    kept = [line for line in lines if env_name(line) not in names]
    if len(kept) == len(lines):
        return text
    return join_lines(kept, newline, trailing)


def env_values(text):
    lines, _, _ = split_lines(text)
    values = {}
    for line in lines:
        name = env_name(line)
        if name is not None:
            values[name] = line.split("=", 1)[1]
    return values


def watch_on(text):
    return env_values(text).get(WATCH_SWITCH, "") not in ("", "0")


def missing_inputs(text):
    values = env_values(text)
    names = WATCH_INPUT_SWITCHES if watch_on(text) else INPUT_SWITCHES
    return [name for name in names if not values.get(name)]


def read(path):
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", newline="") as handle:
        return handle.read()


def write(path, text):
    directory = os.path.dirname(os.path.abspath(path))
    fd, temporary = tempfile.mkstemp(dir=directory, prefix=".tile-filter-autoload.")
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="") as handle:
            handle.write(text)
        os.replace(temporary, path)
    except BaseException:
        if os.path.exists(temporary):
            os.remove(temporary)
        raise


def plan(args):
    autoload_text = read(args.autoload)
    env_text = read(args.env)
    if args.command == "enable":
        switches = list(ENABLE_SWITCHES)
        if args.retries is not None:
            switches.append((RETRIES_SWITCH, str(args.retries)))
        if args.watch is not None:
            switches.append((WATCH_SWITCH, "1" if args.watch else "0"))
        new_autoload = add_autoload_line(autoload_text, args.elf, args.before)
        new_env = set_env(env_text, switches)
    else:
        new_autoload = remove_autoload_line(autoload_text, args.elf)
        new_env = set_env(env_text, [("EDEN_VISIBILITY_AUTOLOAD", "0")])
    new_env = remove_env(new_env, MEASURE_SWITCHES)
    return [(args.autoload, autoload_text, new_autoload), (args.env, env_text, new_env)]


def parse_args(argv):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("command", choices=("enable", "disable"))
    parser.add_argument("--autoload", required=True, help="local copy of autoload.txt")
    parser.add_argument("--env", required=True, help="local copy of /data/eglantineps5/env.txt")
    parser.add_argument("--elf", default=DEFAULT_ELF, help="payload line in autoload.txt")
    parser.add_argument("--before", default=DEFAULT_BEFORE,
                        help="insert the payload line before this entry when it exists")
    parser.add_argument("--retries", type=int, default=None,
                        help=f"write {RETRIES_SWITCH} (1 to {MAX_RETRIES})")
    parser.add_argument("--watch", action=argparse.BooleanOptionalAction, default=None,
                        help=f"write {WATCH_SWITCH}=1 (--no-watch writes 0)")
    parser.add_argument("--check", action="store_true", help="write nothing; exit 1 on a change")
    args = parser.parse_args(argv)
    if args.retries is not None and not 1 <= args.retries <= MAX_RETRIES:
        parser.error(f"--retries must be from 1 to {MAX_RETRIES}")
    if not args.elf or "#" in args.elf or any(c.isspace() for c in args.elf):
        parser.error("--elf must be one payload name without spaces or '#'")
    return args


def main(argv=None):
    args = parse_args(sys.argv[1:] if argv is None else argv)
    changes = plan(args)
    changed = False
    for path, old, new in changes:
        if old == new:
            print(f"unchanged {path}")
            continue
        changed = True
        print(f"{'would change' if args.check else 'changed'} {path}")
        if not args.check:
            write(path, new)
    if args.command == "enable":
        for name in missing_inputs(changes[1][2]):
            mode = "watch" if watch_on(changes[1][2]) else "apply-once"
            print(f"warning: {args.env} does not set {name}; {mode} needs it", file=sys.stderr)
    return 1 if args.check and changed else 0


if __name__ == "__main__":
    sys.exit(main())

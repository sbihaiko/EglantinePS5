#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Start a Samba container on the Mac for the PS5 SMB catalog read (#180).

Serves one folder with the known test file smb-test.nsp over the share "games" and prints the
share address and login for the console. A second run reuses a running container with the same
name and configuration, and replaces a stopped or differently configured one.
"""

import argparse
import hashlib
import json
import os
import pathlib
import shutil
import socket
import subprocess
import sys
import time

ROOT = pathlib.Path(__file__).resolve().parents[1]

CONTAINER_NAME = "eglantineps5-smb-share"
DEFAULT_IMAGE = os.environ.get("SAMBA_IMAGE", "dperson/samba")
SHARE = "games"
USER = "reader"
PASSWORD = "reader-pass"
TEST_FILE = "smb-test.nsp"
TEST_SIZE = 4096
LABEL = "eglantineps5.smb-share"


def test_bytes():
    """The known test file bytes: the 256-byte pattern (i * 7 + 3) & 0xFF, repeated."""
    return bytes(((i * 7 + 3) & 0xFF) for i in range(TEST_SIZE))


TEST_DATA = test_bytes()
TEST_SHA256 = hashlib.sha256(TEST_DATA).hexdigest()


def share_url(host, share, port):
    """The SMB address of the share. Port 445 is the default and stays out of the address."""
    if port == 445:
        return f"smb://{host}/{share}"
    return f"smb://{host}:{port}/{share}"


def detect_lan_ip():
    """The Mac's LAN address, or "" when it cannot be found."""
    if sys.platform == "darwin":
        for interface in ("en0", "en1"):
            result = subprocess.run(["ipconfig", "getifaddr", interface], capture_output=True,
                                    text=True)
            if result.returncode == 0 and result.stdout.strip():
                return result.stdout.strip()
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
        try:
            probe.connect(("192.0.2.1", 9))
            address = probe.getsockname()[0]
            if address and not address.startswith("127."):
                return address
        except OSError:
            pass
    return ""


def port_open(port):
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=1):
            return True
    except OSError:
        return False


def wait_port(port, timeout):
    deadline = time.monotonic() + timeout
    while True:
        if port_open(port):
            return True
        if time.monotonic() >= deadline:
            return False
        time.sleep(0.1)


def fail(message):
    sys.stderr.write(f"start-samba-share: {message}\n")
    return 1


def docker_inspect(name):
    """(running, label) of the named container, or None when it does not exist."""
    format_string = '{{.State.Running}} {{index .Config.Labels "eglantineps5.smb-share"}}'
    result = subprocess.run(
        ["docker", "inspect", "--format", format_string, name],
        capture_output=True, text=True)
    if result.returncode != 0:
        return None
    parts = result.stdout.strip().split(maxsplit=1)
    running = bool(parts) and parts[0] == "true"
    label = parts[1].strip() if len(parts) > 1 else ""
    return running, label


def remove_container(name):
    return subprocess.run(["docker", "rm", "-f", name], capture_output=True, text=True)


def fingerprint(share_dir, port, image):
    config = {
        "dir": str(share_dir),
        "port": port,
        "share": SHARE,
        "user": USER,
        "password": PASSWORD,
        "image": image,
    }
    return hashlib.sha256(json.dumps(config, sort_keys=True).encode()).hexdigest()[:16]


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Start a Samba container on the Mac and print the SMB share address for "
                    "the PS5. Serves one folder with the known test file smb-test.nsp.")
    parser.add_argument("--host", help="Mac LAN address to print (default: detect it)")
    parser.add_argument("--port", type=int, default=445, help="host port for SMB (default: 445)")
    parser.add_argument("--dir", default=str(ROOT / ".scratch" / "smb-share"),
                        help="folder to serve (default: .scratch/smb-share in the repository)")
    parser.add_argument("--name", default=CONTAINER_NAME,
                        help=f"container name (default: {CONTAINER_NAME})")
    parser.add_argument("--image", default=DEFAULT_IMAGE,
                        help=f"Samba image (default: {DEFAULT_IMAGE})")
    parser.add_argument("--timeout", type=float, default=60.0,
                        help="seconds to wait for the SMB port (default: 60)")
    args = parser.parse_args(argv)

    if args.port < 1 or args.port > 65535:
        return fail(f"invalid port: {args.port}")
    if args.timeout < 0:
        return fail(f"invalid timeout: {args.timeout}")

    host = args.host or detect_lan_ip()
    if not host:
        return fail("cannot find the Mac's LAN address; pass --host <address>")

    if shutil.which("docker") is None:
        return fail("docker is not installed")
    info = subprocess.run(["docker", "info"], capture_output=True, text=True)
    if info.returncode != 0:
        detail = info.stderr.strip()
        message = "the Docker daemon is not running; start Docker Desktop"
        if detail:
            message += f" ({detail})"
        return fail(message)

    share_dir = pathlib.Path(args.dir).expanduser().resolve()
    try:
        share_dir.mkdir(parents=True, exist_ok=True)
        target = share_dir / TEST_FILE
        if not target.exists() or target.read_bytes() != TEST_DATA:
            target.write_bytes(TEST_DATA)
    except OSError as error:
        return fail(f"cannot write the test file in {share_dir}: {error}")

    label_value = fingerprint(share_dir, args.port, args.image)
    label = f"{LABEL}={label_value}"
    status = "started"
    existing = docker_inspect(args.name)
    reused = False
    if existing is not None:
        running, existing_label = existing
        if running and existing_label == label:
            if wait_port(args.port, args.timeout):
                status = "reused"
                reused = True
            else:
                remove_container(args.name)
                status = "replaced"
        else:
            remove_container(args.name)
            status = "replaced"

    if not reused:
        run = subprocess.run(
            ["docker", "run", "-d", "--name", args.name, "--label", label,
             "-p", f"{args.port}:445", "-v", f"{share_dir}:/share", args.image,
             "-p", "-u", f"{USER};{PASSWORD}",
             "-s", f"{SHARE};/share;no;no;no;{USER}"],
            capture_output=True, text=True)
        if run.returncode != 0:
            detail = run.stderr.strip() or run.stdout.strip()
            return fail(f"docker run failed: {detail}")
        if not wait_port(args.port, args.timeout):
            remove_container(args.name)
            return fail(f"the Samba container did not open port {args.port} within "
                        f"{args.timeout:g} s")

    url = share_url(host, SHARE, args.port)
    print("SMB share ready")
    print(f"container: {args.name} ({status})")
    print(f"address: {url}")
    print(f"user: {USER}")
    print(f"password: {PASSWORD}")
    print(f"folder: {share_dir}")
    print(f"file: {TEST_FILE} ({TEST_SIZE} bytes, sha256 {TEST_SHA256})")
    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host test of tools/start-samba-share.py (#180).

Runs the script against a fake docker command on PATH and a local listening socket, so the test
needs no Docker daemon and no Samba image. It covers the printed share address and login, the
known test file, the docker run arguments, reuse of a matching running container, replacement of
a stale container, a Docker failure, a container that never opens its port and bad arguments.
"""

import hashlib
import importlib.util
import json
import os
import pathlib
import socket
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "tools" / "start-samba-share.py"

TEST_FILE = "smb-test.nsp"
TEST_SIZE = 4096
TEST_SHA256 = "7486da8f1e13943fae21a0b043f1e99640d7d8ebafb25266478b5cddae1272b5"

FAKE_DOCKER = r'''#!/usr/bin/env python3
import json
import os
import sys

state_path = os.environ["FAKE_DOCKER_STATE"]
log_path = os.environ["FAKE_DOCKER_LOG"]
args = sys.argv[1:]
with open(log_path, "a") as log:
    log.write(json.dumps(args) + "\n")

def load():
    if os.path.exists(state_path):
        with open(state_path) as f:
            return json.load(f)
    return {}

def save(state):
    with open(state_path, "w") as f:
        json.dump(state, f)

state = load()
if not args:
    sys.exit("fake docker: no command")
command = args[0]
if command == "info":
    if not state.get("daemon", True):
        sys.stderr.write("Cannot connect to the Docker daemon at unix:///var/run/docker.sock\n")
        sys.exit(1)
    sys.exit(0)
if command == "inspect":
    name = args[-1]
    container = state.get("containers", {}).get(name)
    if container is None:
        sys.stderr.write(f"Error: No such object: {name}\n")
        sys.exit(1)
    running = "true" if container.get("running") else "false"
    print(f"{running} {container.get('label', '')}")
    sys.exit(0)
if command == "rm":
    name = args[-1]
    state.setdefault("containers", {}).pop(name, None)
    save(state)
    sys.exit(0)
if command == "run":
    if state.get("run_exit", 0) != 0:
        sys.stderr.write(state.get("run_stderr", "docker run failed") + "\n")
        sys.exit(state["run_exit"])
    name = None
    label = ""
    index = 1
    while index < len(args):
        if args[index] == "--name" and index + 1 < len(args):
            name = args[index + 1]
            index += 2
        elif args[index] == "--label" and index + 1 < len(args):
            label = args[index + 1]
            index += 2
        else:
            index += 1
    if name is None:
        sys.stderr.write("fake docker: docker run with no --name\n")
        sys.exit(1)
    state.setdefault("containers", {})[name] = {"running": True, "label": label}
    save(state)
    print("fake-container-id")
    sys.exit(0)
sys.exit(0)
'''


def write_state(path, state):
    path.write_text(json.dumps(state))


class StartSambaShare(unittest.TestCase):
    def setUp(self):
        self.work = pathlib.Path(tempfile.mkdtemp(prefix="start-samba-share-test-"))
        self.bin = self.work / "bin"
        self.bin.mkdir()
        docker = self.bin / "docker"
        docker.write_text(FAKE_DOCKER)
        docker.chmod(0o755)
        self.state = self.work / "state.json"
        self.log = self.work / "docker.log"
        self.share = self.work / "share"
        self.listener = None

    def tearDown(self):
        if self.listener is not None:
            self.listener.close()

    def listen(self):
        self.listener = socket.socket()
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(16)
        return self.listener.getsockname()[1]

    def free_closed_port(self):
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            return probe.getsockname()[1]

    def run_script(self, *args, docker=True):
        env = dict(os.environ)
        env["FAKE_DOCKER_STATE"] = str(self.state)
        env["FAKE_DOCKER_LOG"] = str(self.log)
        if docker:
            env["PATH"] = f"{self.bin}:{env.get('PATH', '')}"
        return subprocess.run([sys.executable, "-B", str(SCRIPT), *args], capture_output=True,
                              text=True, env=env, timeout=60)

    def calls(self):
        if not self.log.exists():
            return []
        return [json.loads(line) for line in self.log.read_text().splitlines() if line]

    def common_args(self, port):
        return ["--host", "192.168.1.20", "--port", str(port), "--dir", str(self.share),
                "--name", "test-smb-share"]

    def test_help_names_the_options(self):
        result = self.run_script("--help")
        self.assertEqual(result.returncode, 0, result.stderr)
        for option in ("--host", "--port", "--dir", "--name", "--timeout"):
            self.assertIn(option, result.stdout)

    def test_unknown_option_is_a_usage_error(self):
        result = self.run_script("--no-such-option")
        self.assertEqual(result.returncode, 2)
        self.assertIn("usage:", result.stderr)

    def test_share_url_omits_the_default_port_and_keeps_another(self):
        self.assertTrue(SCRIPT.exists(), f"{SCRIPT} is missing")
        spec = importlib.util.spec_from_file_location("start_samba_share", SCRIPT)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        self.assertEqual(module.share_url("192.168.1.20", "games", 445), "smb://192.168.1.20/games")
        self.assertEqual(module.share_url("192.168.1.20", "games", 4455),
                         "smb://192.168.1.20:4455/games")

    def test_starts_container_serves_known_file_and_prints_address(self):
        port = self.listen()
        result = self.run_script(*self.common_args(port))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        lines = result.stdout.splitlines()
        self.assertIn("SMB share ready", lines)
        self.assertIn("container: test-smb-share (started)", lines)
        self.assertIn(f"address: smb://192.168.1.20:{port}/games", lines)
        self.assertIn("user: reader", lines)
        self.assertIn("password: reader-pass", lines)
        self.assertIn(f"file: {TEST_FILE} ({TEST_SIZE} bytes, sha256 {TEST_SHA256})", lines)
        target = self.share / TEST_FILE
        self.assertTrue(target.exists(), "the script did not write the test file")
        data = target.read_bytes()
        self.assertEqual(len(data), TEST_SIZE)
        self.assertEqual(hashlib.sha256(data).hexdigest(), TEST_SHA256)
        run = [call for call in self.calls() if call[:1] == ["run"]]
        self.assertEqual(len(run), 1, self.calls())
        args = run[0]
        self.assertIn("-d", args)
        self.assertIn("--name", args)
        self.assertEqual(args[args.index("--name") + 1], "test-smb-share")
        self.assertEqual(args[args.index("-p") + 1], f"{port}:445")
        self.assertEqual(args[args.index("-v") + 1], f"{self.share.resolve()}:/share")
        image = args.index("dperson/samba")
        self.assertEqual(args[image + 1:],
                         ["-p", "-u", "reader;reader-pass", "-s", "games;/share;no;no;no;reader"])
        self.assertIn("--label", args)

    def test_rewrites_a_stale_test_file(self):
        port = self.listen()
        self.share.mkdir(parents=True)
        (self.share / TEST_FILE).write_bytes(b"old bytes")
        result = self.run_script(*self.common_args(port))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        data = (self.share / TEST_FILE).read_bytes()
        self.assertEqual(hashlib.sha256(data).hexdigest(), TEST_SHA256)

    def test_reuses_a_running_container_with_the_same_config(self):
        port = self.listen()
        first = self.run_script(*self.common_args(port))
        self.assertEqual(first.returncode, 0, first.stdout + first.stderr)
        second = self.run_script(*self.common_args(port))
        self.assertEqual(second.returncode, 0, second.stdout + second.stderr)
        self.assertIn("container: test-smb-share (reused)", second.stdout.splitlines())
        runs = [call for call in self.calls() if call[:1] == ["run"]]
        self.assertEqual(len(runs), 1, self.calls())
        self.assertFalse([call for call in self.calls() if call[:1] == ["rm"]], self.calls())

    def test_replaces_a_stopped_container(self):
        port = self.listen()
        write_state(self.state, {"containers": {"test-smb-share": {"running": False, "label": ""}}})
        result = self.run_script(*self.common_args(port))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("container: test-smb-share (replaced)", result.stdout.splitlines())
        calls = self.calls()
        self.assertTrue(any(call[:1] == ["rm"] and call[-1] == "test-smb-share" for call in calls),
                        calls)
        self.assertEqual(len([call for call in calls if call[:1] == ["run"]]), 1, calls)

    def test_replaces_a_container_with_another_folder(self):
        port = self.listen()
        self.assertEqual(self.run_script(*self.common_args(port)).returncode, 0)
        other = self.work / "other-share"
        args = ["--host", "192.168.1.20", "--port", str(port), "--dir", str(other),
                "--name", "test-smb-share"]
        second = self.run_script(*args)
        self.assertEqual(second.returncode, 0, second.stdout + second.stderr)
        self.assertIn("container: test-smb-share (replaced)", second.stdout.splitlines())
        self.assertEqual(len([call for call in self.calls() if call[:1] == ["run"]]), 2)

    def test_docker_daemon_down_reports_it(self):
        port = self.listen()
        write_state(self.state, {"daemon": False})
        result = self.run_script(*self.common_args(port))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Docker daemon", result.stderr)
        self.assertNotIn("Traceback", result.stderr)

    def test_docker_run_failure_reports_the_error(self):
        port = self.listen()
        write_state(self.state, {"run_exit": 1, "run_stderr": "pull access denied"})
        result = self.run_script(*self.common_args(port))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("pull access denied", result.stderr)
        self.assertNotIn("Traceback", result.stderr)

    def test_container_that_never_opens_the_port_is_removed(self):
        port = self.free_closed_port()
        result = self.run_script(*self.common_args(port), "--timeout", "0.3")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("port", result.stderr)
        self.assertNotIn("Traceback", result.stderr)
        calls = self.calls()
        self.assertTrue(any(call[:1] == ["rm"] and call[-1] == "test-smb-share" for call in calls),
                        calls)
        state = json.loads(self.state.read_text())
        self.assertNotIn("test-smb-share", state.get("containers", {}))


if __name__ == "__main__":
    unittest.main(verbosity=2)

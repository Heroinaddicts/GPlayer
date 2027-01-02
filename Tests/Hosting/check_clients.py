"""Black-box Player tests using the actual Runtime, Server and multiplayer sample library."""
from contextlib import ExitStack
import http.server
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time

from package_layout import DEFAULT_PHYSICS_BACKEND, LOGIC, MAC, NO_WINDOW, stage

from check_hosting import Handler, LOOPBACK, finish, launch_server, receive


def args(port, index=1, instance="inst-1"):
    return ["--multiplayer", "--host=127.0.0.1", f"--port={port}", "--transport=udp",
            f"--instance={instance}", f"--client-index={index}"]


def command_line(player):
    def run(options, code, expected):
        result = subprocess.run([player, "--headless", "--frames=3", *options], input=b"",
                                capture_output=True, timeout=5, creationflags=NO_WINDOW)
        assert result.returncode == code and expected in result.stdout + result.stderr, (options, result)
        assert b"GS_CLIENT_CONNECTED " not in result.stdout
        if code:
            assert b"Loaded GameLogic" not in result.stdout, "malformed arguments reached project code"

    run([], 0, b"Opened startup scene")
    selected = ("PhysicsBackend=" + DEFAULT_PHYSICS_BACKEND).encode()
    run(["--physics-backend", DEFAULT_PHYSICS_BACKEND], 0, selected)
    run(["--physics-backend=" + DEFAULT_PHYSICS_BACKEND], 0, selected)
    for flags in [["--physics-backend"], ["--physics-backend="], ["--physics-backend=jolt"],
                  ["--physics-backend=PhysX", "--physics-backend", "Jolt"]]:
        run(flags, 1, b"--physics-backend")
    if sys.platform == "win32":
        with tempfile.TemporaryDirectory() as directory:
            prefix = Path(directory) / "测试 frame"
            timing = f"--frame-timing={prefix}"
            for flags in [["--frame-timing"], ["--frame-timing="], ["--frame-timing=relative"],
                          [timing, timing]]:
                run(flags, 1, b"--frame-timing")
            inherited = dict(os.environ, GAMESPROUT_FRAME_TIMING=str(prefix))
            result = subprocess.run([player, "--headless", "--frames=1"], input=b"", env=inherited,
                                    capture_output=True, timeout=5, creationflags=NO_WINDOW)
            assert result.returncode == 0 and not list(prefix.parent.glob("*-Player.csv")), result
            run([timing], 0, b"Opened startup scene")
            trace, = prefix.parent.glob(f"{prefix.name}-*-Player.csv")
            assert trace.read_text().count("player/frame,") == 3
    run(args(1), 1, b"Multiplayer requires a client GameLogic module")
    valid = args(1)
    direct = "--direct-ipv4=192.0.2.90"
    tcp = [*valid[:3], "--transport=tcp", *valid[4:]]
    for flags in [[direct], tcp + [direct], valid + [direct], valid + ["--direct-ipv4="], valid + [direct, direct]]:
        run(flags, 1, b"invalid/duplicate multiplayer option: --direct-ipv4")
    for flags in [["--server-name=stage"], valid + ["--server-name=stage"]]:
        run(flags, 1, b"Player:")
    run([*tcp[:1], "--host=192.0.2.90", *tcp[2:]], 1, b"requires --transport=udp")
    run([*tcp[:1], "--host=127.0.0.2", *tcp[2:]], 1, b"requires --transport=udp")
    for i, flag in enumerate(valid):
        run(valid[:i] + valid[i + 1:], 1, b"Player:")
        run(valid + [flag], 1, b"Player:")
    for i, bad in [(1, "localhost"), (1, "0.0.0.0"), (2, "0"), (2, "65536"), (2, "12x"),
                   (3, "UDP"), (4, ""), (4, "invalid id"), (5, "-1"), (5, "0"), (5, "4294967296")]:
        run(valid[:i] + [valid[i].split("=")[0] + "=" + bad] + valid[i + 1:], 1, b"Player:")
    print("PASS single player, missing client ABI, incomplete/duplicate/invalid arguments")


def clean(process):
    if process.poll() is None:
        process.kill()
        process.wait(timeout=4)
    for stream in (process.stdin, process.stdout, process.stderr):
        if stream:
            stream.close()


def check_scripts(lines, *allowed, end_failed=False):
    probes = [line for line in lines if line.startswith(b"PROBE ")]
    phases = [b"construct", b"initialize", b"release"]
    assert len(probes) == len(allowed) * len(phases), lines
    for target in allowed:
        prefix = b"PROBE " + target + b" "
        assert [line.removeprefix(prefix) for line in probes if line.startswith(prefix)] == phases, lines
        if not end_failed:
            assert b"SERVICES " + target + b" release" in lines, lines
    print("PASS script lifecycle", *[name.decode() for name in allowed])


def check_offline_and_server(player, server, config=False):
    # Offline and online clients both execute Client + Common.
    game = subprocess.run([player, "--headless", "--frames=3"], input=b"", capture_output=True, timeout=8,
                          creationflags=NO_WINDOW)
    assert game.returncode == 0, game
    check_scripts(game.stdout.splitlines(), b"Client", b"Common")
    if config:
        assert game.stdout.count(b"CONFIG snapshot") == 4, game
    assert b"[Game:37] host-init" in game.stderr and b"[Game:38] host-pump" in game.stderr, game
    with http.server.HTTPServer((LOOPBACK, 0), Handler) as controller:
        controller.timeout = 10
        process = launch_server(controller, 18103, server, "b102")
        try:
            assert receive(controller, "failed", 1, "stop")["code"] == "DOMAIN_PROBE_DONE"
        finally:
            output = finish(process, 1)
        check_scripts(output.encode().splitlines(), b"Server", b"Common")
        if config:
            assert output.count("CONFIG snapshot") == 4, output
        assert "[Game:37] host-init" in output, output


def check_config(server, player, generator, client_logic, server_logic):
    with tempfile.TemporaryDirectory(prefix="gs-config-") as temp:
        host = Path(temp) / "host"
        executable = stage(host, server, server_logic)
        subprocess.run([generator, host, "--config"], check=True, timeout=10, creationflags=NO_WINDOW)
        client = stage(Path(temp) / "client", player, client_logic, game=host / "Game")
        check_offline_and_server(client, executable, config=True)


class Client:
    def __init__(self, stack, player, port, index, instance="inst-1"):
        self.child = subprocess.Popen([player, "--headless", *args(port, index, instance)],
                                      stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                      creationflags=NO_WINDOW)
        stack.callback(clean, self.child)
        self.expected = f"GS_CLIENT_CONNECTED {index} {instance}".encode()
        self.ready = threading.Event()
        self.lines = []
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()

    def _read(self):
        for line in self.child.stdout:
            self.lines.append(line.rstrip())
            if self.lines[-1] == self.expected:
                self.ready.set()

    def connected(self):
        assert self.ready.wait(timeout=6) and self.child.poll() is None, self.lines

    def exited(self, code, connected=True, error=None):
        self.child.wait(timeout=8)
        self.reader.join(timeout=2)
        assert not self.reader.is_alive() and self.child.returncode == code, self.lines
        signals = [line for line in self.lines if line.startswith(b"GS_CLIENT_CONNECTED ")]
        assert signals == ([self.expected] if connected else []), self.lines
        assert error is None or any(error in line for line in self.lines), self.lines


def count(port, expected):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
        probe.settimeout(.2)
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline:
            probe.sendto(b"players", (LOOPBACK, port))
            try:
                if probe.recvfrom(128) == (str(expected).encode(), (LOOPBACK, port)):
                    return
            except TimeoutError:
                pass
    raise AssertionError(f"server did not report {expected} players")


def exercise(server, player):
    # A project-defined transport is local only, even with a valid client export.
    result = subprocess.run([player, "--headless", "--multiplayer", "--host=127.0.0.2", "--port=1",
                             "--transport=udp", "--instance=inst-1", "--client-index=1"],
                            input=b"", capture_output=True, timeout=5, creationflags=NO_WINDOW)
    assert result.returncode == 1 and b"require Framework replication" in result.stderr, result
    assert b"GS_CLIENT_CONNECTED " not in result.stdout
    with http.server.HTTPServer((LOOPBACK, 0), Handler) as controller, ExitStack() as stack:
        controller.timeout = 10
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
            probe.bind((LOOPBACK, 0))
            port = probe.getsockname()[1]
        host = launch_server(controller, port, server, "b102")
        stack.callback(clean, host)
        receive(controller, "ready", 1, lease=40)
        a = Client(stack, player, port, 1)
        b = Client(stack, player, port, 2)
        # Either both admissions coalesce or the first client arrives a window earlier.
        seq = 2
        heartbeat = receive(controller, "heartbeat", seq, lease=40)
        if heartbeat["players"] == 1:
            seq += 1
            heartbeat = receive(controller, "heartbeat", seq, lease=40)
        assert heartbeat["players"] == 2 and heartbeat["progress"] > 0, heartbeat
        a.connected()
        b.connected()
        count(port, 2)
        # A partial line must not pause input, simulation or UDP heartbeats.
        a.child.stdin.write(b"st")
        a.child.stdin.flush()
        Client(stack, player, port, 1).exited(1, False, b"JOIN_REJECTED")
        Client(stack, player, port, 3, "different").exited(1, False, b"INSTANCE_MISMATCH")
        seq += 1
        stable = receive(controller, "heartbeat", seq, lease=40)
        assert stable["players"] == 2 and stable["progress"] > heartbeat["progress"], stable
        print(f"PASS simultaneous clients, two players at step {stable['progress']}, rejected duplicate/wrong instance")
        a.child.stdin.write(b"op\r\n")
        a.child.stdin.flush()
        remaining = receive(controller, "heartbeat", seq + 1, lease=40)
        assert remaining["players"] == 1 and remaining["progress"] > stable["progress"], remaining
        a.exited(0)
        count(port, 1)
        b.child.stdin.close()
        empty = receive(controller, "heartbeat", seq + 2, lease=40)
        assert empty["players"] == 0 and empty["progress"] > remaining["progress"], empty
        b.exited(0)
        count(port, 0)
        print("PASS stop and EOF, server counts 2 -> 1 -> 0")
        again = Client(stack, player, port, 1)
        again.connected()
        returned = receive(controller, "heartbeat", seq + 3, "stop")
        assert returned["players"] == 1 and returned["progress"] > empty["progress"], returned
        finish(host, 0)
        again.exited(1, error=b"CONNECTION_LOST")
        print("PASS seat reuse, server loss detected by project and client exited")


def main(server, player, logic, server_logic, fixture, server_fixture):
    with tempfile.TemporaryDirectory(prefix="gs-players-") as temp:
        host = Path(temp) / "server"
        client = Path(temp) / "client"
        shutil.copytree(server.parent, host)
        executable = stage(client, player, host / LOGIC, game=host / "Game")
        client = executable.parent
        # The installed server image must never initialize in a client process.
        for options in ([], args(1)):
            wrong = subprocess.run([executable, "--headless", "--frames=1", *options], input=b"",
                                   capture_output=True, timeout=8, creationflags=NO_WINDOW)
            assert wrong.returncode == 1 and b"target mismatch" in wrong.stderr, wrong
            assert b"Loaded GameLogic" not in wrong.stdout, wrong
        manifest = (client.parent / "Resources" if MAC else client) / "Game/Player.json"
        original = manifest.read_bytes()
        manifest.write_text(json.dumps(dict(json.loads(original), GameLogic=False)), encoding="utf-8")
        (client / LOGIC).unlink()
        command_line(executable)
        manifest.write_bytes(original)
        shutil.copy2(fixture, client / LOGIC)
        shutil.copy2(fixture, host / LOGIC)
        with http.server.HTTPServer((LOOPBACK, 0), Handler) as controller:
            controller.timeout = 10
            wrong = launch_server(controller, 18103, host / server.name, "b102")
            try:
                assert receive(controller, "failed", 1, "stop")["code"] == "FRAMEWORK_TARGET_MISMATCH"
            finally:
                output = finish(wrong, 1)
            assert "Loaded GameLogic" not in output and "PROBE " not in output, output
        shutil.copy2(server_fixture, host / LOGIC)
        check_offline_and_server(executable, host / server.name)
        with ExitStack() as stack:
            for index, start_failed, end_failed in ((1, False, False), (2, True, False),
                                                    (3, False, True), (4, True, True)):
                game = Client(stack, executable, 1, index)
                game.exited(int(start_failed or end_failed), connected=not start_failed,
                            error=b"INIT_FAILED" if start_failed else None)
                assert game.lines.count(b"STOP_BEFORE_END") == 1 and b"INVALID_STOP" not in game.lines, game.lines
                errors = [line for line in game.lines if b"Cannot stop gameplay" in line]
                assert len(errors) == int(end_failed), game.lines
                check_scripts(game.lines, b"Client", b"Common", end_failed=end_failed)
                assert game.lines.index(b"STOP_BEFORE_END") < game.lines.index(b"PROBE Client release"), game.lines
        print("PASS SDL close and failed Start call Stop once, preserve EndExecution failures and release scripts")
        shutil.copy2(logic, client / LOGIC)
        shutil.copy2(server_logic, host / LOGIC)
        exercise(host / server.name, executable)


if __name__ == "__main__":
    if sys.argv[1] == "--config":
        check_config(*map(Path, sys.argv[2:]))
    else:
        main(*map(Path, sys.argv[1:]))

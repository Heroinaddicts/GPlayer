"""Runs the real GameSproutServer with a local scripted controller."""
import datetime as dt
import http.server
import json
from pathlib import Path
import shutil
import tempfile
import secrets
import socket
import subprocess
import sys
import time

from package_layout import LOGIC, LINUX, MAC, NO_WINDOW, RUNTIME, SDL, client_manifest

LOOPBACK = "127.0.0.1"
TOKEN = secrets.token_hex(32)
RUNNER = []


def utc(seconds):
    return (dt.datetime.now(dt.timezone.utc) + dt.timedelta(seconds=seconds)).strftime("%Y-%m-%dT%H:%M:%S.%f000Z")


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        data = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.report = (self.path, self.headers["Authorization"], json.loads(data))
        if getattr(self.server, "raw_reply", None) is not None:
            self.wfile.write(self.server.raw_reply)
            return
        if self.path.endswith("/drained"):
            # Verify the project closed the endpoint before the controller replies.
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as listener:
                listener.bind((LOOPBACK, self.server.released_port))
                self.server.closed_before_ack = True
        body = json.dumps(self.server.reply).encode()
        self.send_response(self.server.status)
        if self.server.status == 307:
            self.send_header("Location", "/unexpected")
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def receive(server, action, seq, directive="continue", status=200, lease=20, error="NOT_INITIALIZED", state="Ready"):
    server.status = status
    server.report = None
    server.reply = {"ackSeq": seq, "state": state, "revision": seq + 1, "directive": directive,
                    "deadline": utc(10) if directive != "continue" else None, "leaseExpiresAt": utc(lease)}
    if status == 409:
        server.reply = {"error": {"code": error}}
    server.handle_request()
    assert server.report, f"no {action} report"
    path, authorization, payload = server.report
    assert path == f"/v1/instances/inst-1/{action}" and authorization == "Bearer " + TOKEN
    assert payload["generation"] == 1 and payload["launchId"] == "launch-1" and payload["seq"] == seq
    return payload


def launch_server(server, port, exe, build, *, cwd=None, options=(), **changes):
    request = dict(controlBaseUrl="http://127.0.0.1:" + str(server.server_port), token=TOKEN,
                   instanceId="inst-1", allocationId="alloc-1", launchId="launch-1",
                   generation=1, buildId=build, profileId="encounter", hostProtocol=1,
                   listener=dict(host=LOOPBACK, port=port, transport="udp"), context={"sessionRef": "host-test"}, startupDeadline=utc(20))
    request.update(changes)
    child = subprocess.Popen([*RUNNER, exe, "--hosted", *options], cwd=cwd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             creationflags=NO_WINDOW)
    child.stdin.write((json.dumps(request) + "\n").encode())
    child.stdin.close()
    child.stdin = None
    return child


def launch(server, port, exe=None, **changes):
    return launch_server(server, port, exe or EXE, BUILD, **changes)


def finish(child, expected):
    try:
        output = child.communicate(timeout=4)[0].decode(errors="replace")
    finally:
        if child.poll() is None:
            child.kill()
            child.wait()
    assert TOKEN not in output
    print(output, end="")
    assert child.returncode == expected
    if not expected:
        assert "Opened headless world" in output
    return output


def invalid_packages(server, port):
    with tempfile.TemporaryDirectory(prefix="gs-server-load-") as temp:
        root = Path(temp) / "test"
        shutil.copytree(Path(EXE).parent, root)
        for file, field, value, expected in (
            ("Server.json", "hostProtocol", 2, "BUILD_MISMATCH"),
            ("Player.json", "Headless", False, "SERVER_PROFILE_REQUIRED"),
            ("Player.json", "Headless", None, "INVALID_PLAYER_MANIFEST"),
            ("Player.json", "GameLogic", False, "SERVER_PROFILE_REQUIRED"),
            ("ProjectSettings.json", "PhysicsBackend", None, "INVALID_PROJECT_SETTINGS"),
            ("ProjectSettings.json", "PhysicsBackend", "physx", "INVALID_PROJECT_SETTINGS"),
            ("ProjectSettings.json", "SimulationHz", None, "INVALID_PROJECT_SETTINGS"),
            ("ProjectSettings.json", "SimulationHz", 121, "INVALID_PROJECT_SETTINGS"),
        ):
            path = root / "Game" / file
            before = path.read_bytes()
            config = json.loads(before)
            if field == "Headless" and value is False:
                config = client_manifest(config)
            elif value is None:
                del config[field]
            else:
                config[field] = value
            path.write_text(json.dumps(config), encoding="utf-8")
            options = ["--physics-backend=Jolt"] if field == "PhysicsBackend" else []
            child = launch(server, port, exe=root / Path(EXE).name, options=options)
            try:
                assert receive(server, "failed", 1, "stop")["code"] == expected
            finally:
                output = finish(child, 1)
                path.write_bytes(before)
            if field in ("PhysicsBackend", "SimulationHz"):
                assert "Game/ProjectSettings.json:" in output and field in output, output
                assert "Opened headless world" not in output, output
        library = root / LOGIC
        library.unlink()
        for code in ("GAME_LOGIC_LOAD_FAILED", "FRAMEWORK_VERSION_MISMATCH"):
            if code == "FRAMEWORK_VERSION_MISMATCH":
                shutil.copyfile(root / (RUNTIME if LINUX else SDL), library)  # Valid library without the project ABI
            child = launch(server, port, exe=root / Path(EXE).name)
            try:
                assert receive(server, "failed", 1, "stop")["code"] == code
            finally:
                finish(child, 1)


def check_posix_control(server, exe, build):
    # Deliberately mismatch the build so no Runtime or project code is needed.
    def start(**fields):
        return launch_server(server, 18103, exe, "wrong-" + build, **fields)

    for deadline in ("2099-02-29T00:00:00Z", "2099-01-01T24:00:00Z", "2099-01-01T00:00:00.1234567890Z",
                     "2099-01-01T00:00:00+00:00", "9999-12-31T23:59:59Z", utc(-1)):
        assert "authorization failed" in finish(start(startupDeadline=deadline), 1)
    for launch in (dict(controlBaseUrl="http://localhost:1234"), dict(token="bad\r\nheader")):
        assert "authorization failed" in finish(start(**launch), 1)

    for suffix in ("Z", ".1Z", ".123456789Z"):
        child = start(startupDeadline=utc(20).split(".")[0] + suffix)
        try:
            assert receive(server, "failed", 1, "stop")["code"] == "BUILD_MISMATCH"
        finally:
            finish(child, 1)

    child = start()
    try:
        receive(server, "failed", 1, status=307)
    finally:
        assert "authorization failed" in finish(child, 1)
    # Redirects must not forward the credential or trigger a retry.
    server.report = None
    timeout = server.timeout
    server.timeout = .1
    server.handle_request()
    server.timeout = timeout
    assert server.report is None


def check_linux_http(server, exe, build):
    # A mismatched build elicits a final report without starting the world.
    # Check HTTP framing separately from the Hosting JSON and retry logic.
    def start():
        return launch_server(server, 18103, exe, "wrong-" + build)

    reply = '{"ackSeq":1,"message":"回执"}'.encode()
    status = b"HTTP/1.0 200 OK\r\n"
    length = f"cOntent-Length: {len(reply)}\r\n".encode()
    for raw, accepted in (
        (status + length + b"\r\n" + reply, True),
        (status + b"\r\n" + reply, True),
        (status + length * 2 + b"\r\n" + reply, False),
        (status + b"Content-Length: 16385\r\n\r\n", False),
        (status + b'\r\n{"ackSeq":1,"message":"\xed\xa0\x80"}', False),
    ):
        server.raw_reply = raw
        child = start()
        try:
            receive(server, "failed", 1)
        finally:
            server.raw_reply = None
            output = finish(child, 1)
            assert ("authorization failed" not in output) == accepted

    server.raw_reply = status + length + b"\r\n" + reply[:-1]
    child = start()
    try:
        partial = receive(server, "failed", 1)
        server.raw_reply = None
        assert receive(server, "failed", 1) == partial
    finally:
        server.raw_reply = None
        output = finish(child, 1)
        assert "authorization failed" not in output


def check(server):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as occupied:
        occupied.bind((LOOPBACK, 0))
        port = occupied.getsockname()[1]
        child = launch(server, port)
        try:
            first = receive(server, "failed", 1, status=409)
            failure = receive(server, "failed", 1, "stop")
            assert first == failure
            assert (failure["stage"], failure["code"]) == ("bind", "PORT_IN_USE")
        finally:
            finish(child, 1)

    invalid_packages(server, port)
    child = launch(server, port, buildId="wrong-" + BUILD)
    try:
        assert receive(server, "failed", 1, "stop")["stage"] == "init"
    finally:
        finish(child, 1)

    for stage in ("init", "run", "drain"):
        child = launch(server, port, context={"failStage": stage})
        try:
            if stage != "init":
                receive(server, "ready", 1, "drain" if stage == "drain" else "continue")
            failure = receive(server, "failed", 1 if stage == "init" else 2, "stop")
            assert failure["stage"] == stage and failure["code"] == "FIXTURE_" + stage.upper()
        finally:
            finish(child, 1)

    child = launch(server, port, context={"startDelayMs": "5700"})
    try:
        progress = receive(server, "heartbeat", 1, state="Initializing")
        assert progress["players"] == 0 and progress["progress"] > 0
        receive(server, "ready", 2, "stop")
    finally:
        finish(child, 0)

    child = launch(server, port)
    try:
        receive(server, "ready", 1, status=409, error="STALE_GENERATION")
    finally:
        finish(child, 1)

    child = launch(server, port)
    try:
        rejected = receive(server, "ready", 1, status=409)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as denied:
            denied.settimeout(.1)
            denied.sendto(b"ping", (LOOPBACK, port))
            try:
                denied.recvfrom(32)
                raise AssertionError("served before authorization")
            except TimeoutError:
                pass
        ready = receive(server, "ready", 1)
        assert ready == rejected and ready["buildId"] == BUILD and ready["hostProtocol"] == 1
        assert ready["listener"] == dict(host=LOOPBACK, port=port, transport="udp")
        time.sleep(.15)  # allow the project to receive Serving on its owner thread
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
            probe.settimeout(1)
            for message, reply in [(b"ping", b"pong"), (b"instance", b"inst-1"),
                                   (b"sessionRef", b"host-test"), (b"join", b"joined")]:
                probe.sendto(message, (LOOPBACK, port))
                assert probe.recvfrom(64) == (reply, (LOOPBACK, port))
            joined = time.monotonic()
            lost = receive(server, "heartbeat", 2, status=503)
            failed = time.monotonic()
            assert failed - joined < 2 and lost["players"] == 1 and lost["progress"] > 0, lost
            # Leave while the failed one-player snapshot still owns seq 2.
            probe.sendto(b"leave", (LOOPBACK, port))
            assert probe.recvfrom(64) == (b"left", (LOOPBACK, port))
            first = receive(server, "heartbeat", 2)
            retried = time.monotonic()
            assert first == lost and .17 <= retried - failed < 2, first
            empty = receive(server, "heartbeat", 3)
            emptied = time.monotonic()
            assert .20 <= emptied - retried < 2 and empty["players"] == 0, empty
            assert empty["progress"] > first["progress"]
            probe.sendto(b"join", (LOOPBACK, port))
            assert probe.recvfrom(64) == (b"joined", (LOOPBACK, port))
            again = receive(server, "heartbeat", 4)
            stable = time.monotonic()
            assert .08 <= stable - emptied < 2 and again["players"] == 1 and again["progress"] > empty["progress"]
            # A transient zero inside the merge window must not be published.
            probe.sendto(b"leave", (LOOPBACK, port))
            assert probe.recvfrom(64) == (b"left", (LOOPBACK, port))
            probe.sendto(b"join", (LOOPBACK, port))
            assert probe.recvfrom(64) == (b"joined", (LOOPBACK, port))
            second = receive(server, "heartbeat", 5, "drain")
            assert 4.8 <= time.monotonic() - stable < 7
            assert second["players"] == 1 and second["progress"] > again["progress"]
            print(f"count 1 -> 0 -> 1, retry {retried-failed:.3f}s, empty {emptied-retried:.3f}s, "
                  f"rejoin {stable-emptied:.3f}s, fixed steps {again['progress']} -> {second['progress']}")
            time.sleep(.1)
            assert child.poll() is None, "exited before client left"
            probe.settimeout(.15)
            probe.sendto(b"ping", (LOOPBACK, port))
            try:
                probe.recvfrom(32)
                raise AssertionError("served after drain")
            except TimeoutError:
                pass
            probe.sendto(b"leave", (LOOPBACK, port))
            assert probe.recvfrom(64) == (b"left", (LOOPBACK, port))
            server.released_port = port
            server.closed_before_ack = False
            receive(server, "drained", 6, "stop")
            assert server.closed_before_ack
    finally:
        finish(child, 0)

    for directive, expected in (("stop", 0), ("continue", 1)):
        child = launch(server, port)
        try:
            receive(server, "ready", 1, directive, lease=1)
        finally:
            finish(child, expected)

    child = launch(server, port)
    try:
        receive(server, "ready", 1, lease=7)
        start = time.monotonic()
        receive(server, "heartbeat", 2, status=503)
        server.server_close()
    finally:
        finish(child, 1)
    elapsed = time.monotonic() - start
    print(f"controller disconnected, seven-second lease expired after {elapsed:.3f}s")
    assert 6.5 <= elapsed < 9

    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as released:
        released.bind((LOOPBACK, port))


if __name__ == "__main__":
    EXE, BUILD, *RUNNER = sys.argv[1:]
    ARGS = [EXE, "--hosted"]
    address = "--direct-ipv4=127.0.0.1"
    for bad in ([EXE], [EXE, "--headless"], ARGS + ["--frames=1"], ARGS + [address, address],
                ARGS + ["--host=127.0.0.1"],
                ARGS + ["--direct-ipv4="], ARGS + ["--direct-ipv4=0.0.0.1"], ARGS + ["--direct-ipv4=server"],
                ARGS + ["--direct-ipv4=0.0.0.0", address]):
        result = subprocess.run([*RUNNER, *bad], input=b"", capture_output=True, timeout=4, creationflags=NO_WINDOW)
        assert result.returncode == 1 and b"requires --hosted" in result.stderr
    for flags in [["--physics-backend"], ["--physics-backend="], ["--physics-backend=invalid_backend"],
                  ["--physics-backend", "Jolt", "--physics-backend=PhysX"]]:
        bad = subprocess.run([*RUNNER, *ARGS, *flags], input=b"{}", capture_output=True, timeout=4, creationflags=NO_WINDOW)
        assert bad.returncode == 1 and b"--physics-backend" in bad.stderr, bad
        assert b"invalid_backend" not in bad.stderr + bad.stdout
    for flags in [[address], ["--direct-ipv4=0.0.0.0"], [address, "--physics-backend", "Jolt"],
                  ["--physics-backend=PhysX", address]]:
        valid = subprocess.run([*RUNNER, *ARGS, *flags], input=b"{}", capture_output=True, timeout=4, creationflags=NO_WINDOW)
        assert valid.returncode == 1 and b"launch or control authorization failed" in valid.stderr, valid
    if sys.platform == "win32":
        timing = f"--frame-timing={Path(EXE).resolve().parent / '测试 frame'}"
        for flags in [[timing, address], [address, timing], ["--frame-timing=relative"], [timing, timing]]:
            result = subprocess.run([*ARGS, *flags], input=b"{}", capture_output=True, timeout=4, creationflags=NO_WINDOW)
            expected = b"launch or control authorization failed" if address in flags else b"--frame-timing"
            assert result.returncode == 1 and expected in result.stderr, (flags, result)
    for malformed in (b"{}\n{}\n", b"{}\n", b"{"):
        result = subprocess.run([*RUNNER, *ARGS], input=malformed, capture_output=True, timeout=4, creationflags=NO_WINDOW)
        assert result.returncode == 1
    with http.server.HTTPServer((LOOPBACK, 0), Handler) as controller:
        controller.timeout = 7
        if MAC or LINUX:
            check_posix_control(controller, EXE, BUILD)
        if LINUX:
            check_linux_http(controller, EXE, BUILD)
        check(controller)

"""Real GameSproutServer + two headless Player processes, using the script compiler."""
from contextlib import ExitStack, contextmanager
from concurrent.futures import ThreadPoolExecutor
import argparse
import errno
import hashlib
import heapq
import http.server
import json
import os
from pathlib import Path
import queue
import random
import secrets
import select
import shutil
import socket
import stat
import subprocess
import sys
import tempfile
import threading
import time

from package_layout import DEFAULT_PHYSICS_BACKEND, LOGIC, MAC, NO_WINDOW, RUNTIME, stage

from check_hosting import Handler, LOOPBACK, launch_server, receive
from check_clients import clean


def write_json(path, obj):
    path.write_text(json.dumps(obj), encoding="utf-8")


def compile_project(root, tool, scripts=Path(__file__).parent / "Replication"):
    assets = root / "Assets"
    assets.mkdir(parents=True, exist_ok=True)
    (root / "Info").mkdir(exist_ok=True)
    write_json(root / "Info/GameLogic.json", {"Version": 1, "Guid": "f00112233445566778899aabbccddeef"})
    # The scene fixture binds the first two source GUIDs to the server and client scripts.
    names = ["Rules.h", "Display.h"]
    names.extend(sorted(p.name for p in scripts.glob("*.h") if p.name not in names))
    names.extend(("Rules.cpp", "Display.cpp"))
    for n, name in enumerate(names, 1):
        if name.endswith(".cpp"):
            (assets / name).write_text('#include "' + name[:-4] + '.h"\n', encoding="utf-8")
        else:
            shutil.copyfile(scripts / name, assets / name)
        write_json(assets / (name + ".meta"), {"Version": 1, "ImporterType": "Script",
                                                "Guid": str(n) + "00112233445566778899aabbccddeef"})
    env = dict(os.environ, PATH=str(tool.parent.parent) + os.pathsep + os.environ["PATH"])
    subprocess.run([tool, f"--ProjectRoot={root}"], check=True, timeout=160, env=env,
                   creationflags=NO_WINDOW)
    return root / "Library/ScriptBuild/Build/Output" / LOGIC


class Process:
    def __init__(self, stack, child, name):
        self.child = child
        self.lines = []
        self.name = name
        stack.callback(clean, child)
        self.reader = threading.Thread(target=self.read, daemon=True)
        self.reader.start()
        print(name, "PID", child.pid, flush=True)

    def read(self):
        for line in self.child.stdout:
            value = line.decode(errors="replace").rstrip()
            self.lines.append(value)
            if value.startswith(("RULE ", "INITIAL ", "VIEW ", "GS_CLIENT_CONNECTED ", "GATE ", "REPLY ",
                                 "TIMELINE ", "READY ", "AUTHORITY ", "SIGNAL ", "DONE ")):
                print(self.name, value, flush=True)

    def expect(self, line):
        deadline = time.monotonic() + 12
        while line not in self.lines:
            if self.child.poll() is not None or time.monotonic() > deadline:
                raise AssertionError((self.name, line, self.child.poll(), self.lines[-20:]))
            time.sleep(.01)

    def check(self, prefix, expected):
        values = [s.removeprefix(prefix) for s in self.lines if s.startswith(prefix)]
        assert values == expected, (self.name, prefix, expected, values)

    def finish(self, code=0):
        self.child.wait(timeout=8)
        self.reader.join(timeout=2)
        assert not self.reader.is_alive() and self.child.returncode == code, (self.name, self.lines[-20:])


def pump(controller, reports, stop):
    # Script compilation and process startup need not fit in a single heartbeat.
    seq = 2
    while True:
        stopping = stop.is_set()
        report = receive(controller, "heartbeat", seq, "stop" if stopping else "continue", lease=40)
        if stopping:
            return
        if report["progress"] > 0:
            print("heartbeat", report["progress"], "players", report["players"], flush=True)
            reports.put((time.monotonic(), report["players"]))
        seq += 1


def prepare_packages(root, args, logic, *, clients=("a", "b"), with_assets=False):
    host = root / "Package"
    host.mkdir(parents=True)
    mode = "--replication-assets" if with_assets else "--replication"
    subprocess.run([args.fixture, host, mode], check=True, timeout=10,
                   creationflags=NO_WINDOW)
    server = stage(host, args.server, logic)
    mesh = {"Guid": "a9dccaec0efe4b41876aacd10835c2a8", "LocalID": 17} if with_assets else None
    players = [stage(root / name, args.player, logic, game=host / "Game", scene_mesh=mesh)
               for name in clients]
    for exe in players:
        # Keep the manifest and all local resources. A replication client must
        # never open the startup scene, including before it can contact a server.
        game = (exe.parent.parent / "Resources" if MAC else exe.parent) / "Game"
        scene = json.loads((game / "Player.json").read_bytes())["Scenes"][0]
        (game / "Artifact" / f"{scene['Guid']}_{scene['LocalID']}.gsasset").unlink()
    for name in (RUNTIME, LOGIC):
        hashes = {hashlib.sha256((exe.parent / name).read_bytes()).hexdigest() for exe in (server, *players)}
        assert len(hashes) == 1, (name, hashes)
        print(name, hashes.pop())
    return server, players


def check_interrupted_join(players):
    with ExitStack() as stack:
        sink = stack.enter_context(socket.socket(socket.AF_INET, socket.SOCK_DGRAM))
        sink.bind((LOOPBACK, 0))
        waiting = launch_client(stack, players, 1, sink.getsockname()[1], "inst-1", LOOPBACK)
        deadline = time.monotonic() + 8
        while not select.select([sink], [], [], .05)[0]:
            if waiting.child.poll() is not None or time.monotonic() >= deadline:
                raise AssertionError(("Client failed to start its link without a scene", waiting.lines[-20:]))
        assert sink.recvfrom(65535)[0]
        waiting.child.stdin.write(b"stop\n")
        waiting.child.stdin.flush()
        waiting.finish()
        for prefix in ("GS_CLIENT_CONNECTED ", "GS_CLIENT_SYNC_PROGRESS ", "INITIAL ", "VIEW ", "RULE ", "PhysicsBackend="):
            waiting.check(prefix, [])
    print("PASS interrupted join without opening the startup scene or executing game logic")


def launch_client(stack, players, index, port, instance, host, *, options=(), player_id=None, login_attempt=None):
    if player_id is None:
        player_id = index
    if login_attempt is None:
        login_attempt = secrets.randbelow((1 << 64) - 1) + 1
    exe = players[index - 1]
    return Process(stack, subprocess.Popen(
        [exe, "--headless", "--multiplayer", "--host=" + host, f"--port={port}",
         "--transport=udp", f"--instance={instance}", f"--client-index={index}",
         f"--player-id={player_id}", f"--login-attempt={login_attempt}", *options],
        cwd=exe.parent, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        creationflags=NO_WINDOW), f"client{index}")


def start_client(stack, players, index, initial, port, instance, host=LOOPBACK):
    proc = launch_client(stack, players, index, port, instance, host)
    connected = f"GS_CLIENT_CONNECTED {index} {instance}"
    proc.expect(connected)
    prefix = f"GS_CLIENT_SYNC_PROGRESS {index} {instance} "
    progress = [line for line in proc.lines if line.startswith("GS_CLIENT_SYNC_PROGRESS ")]
    assert progress and progress[0] == prefix + "1", proc.lines[-20:]
    previous = 0
    for line in progress:
        sequence = int(line.removeprefix(prefix))
        assert line == prefix + str(sequence) and sequence > previous, progress
        assert proc.lines.index(line) < proc.lines.index(connected), proc.lines
        previous = sequence
    proc.expect(f"INITIAL {initial} 1")
    return proc


def reserve_direct_port(stack, destination):
    # Port reservations differ by protocol and address on Windows. Retain
    # every successful bind until the test hands only destination UDP to the server.
    # Try the OS choice once. Adjacent TCP assignments can all fall in one
    # excluded UDP range. Step by seven of sixteen bands (coprime), varying
    # the offset so independent test runs do not retry the same ports.
    attempts = 16
    low = 16384
    width = (65536 - low) // attempts
    port = 0
    for attempt in range(attempts):
        with ExitStack() as candidate:
            tcp = candidate.enter_context(socket.socket(socket.AF_INET, socket.SOCK_STREAM))
            local_tcp = candidate.enter_context(socket.socket(socket.AF_INET, socket.SOCK_STREAM))
            trap = candidate.enter_context(socket.socket(socket.AF_INET, socket.SOCK_DGRAM))
            unavailable = candidate.enter_context(socket.socket(socket.AF_INET, socket.SOCK_DGRAM))
            try:
                tcp.bind((destination, port))
                port = tcp.getsockname()[1]
                local_tcp.bind((LOOPBACK, port))
                trap.bind((LOOPBACK, port))
                unavailable.bind((destination, port))
                tcp.listen()
                local_tcp.listen()
            except OSError as exc:
                conflict = (exc.errno in (errno.EADDRINUSE, errno.EACCES) or
                            getattr(exc, "winerror", None) in (10048, 10013))
                if not conflict or attempt + 1 == attempts:
                    raise
                band = ((port - low) // width + 7) % attempts
                port = low + band * width + random.randrange(width)
                continue
            stack.enter_context(candidate.pop_all())
            return port, unavailable, trap, tcp, local_tcp


def direct_connection(server, players):
    # Windows routes the full 127/8 range to loopback. Keep all traffic local
    # and make any accidental connection to the default address observable.
    destination = "127.0.0.2"

    def start_server(port, *, direct=True):
        return Process(stack, launch_server(controller, port, server, "b102", cwd=server.parent,
                       options=["--direct-ipv4=" + destination] if direct else [],
                       listener=dict(host=LOOPBACK, port=port, transport="udp")), "server")

    with http.server.HTTPServer((LOOPBACK, 0), Handler) as controller, ExitStack() as stack:
        controller.timeout = 12
        for address in (LOOPBACK, destination):
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as occupied:
                occupied.bind((address, 0))
                failed = start_server(occupied.getsockname()[1], direct=address == destination)
                failure = receive(controller, "failed", 1, "stop")
                assert (failure["stage"], failure["code"]) == ("bind", "REPLICATION_BIND_FAILED"), failure
                failed.finish(1)
                print("PASS occupied game interface", address, failure["stage"], failure["code"])
        port, unavailable, trap, tcp, local_tcp = reserve_direct_port(stack, destination)
        with unavailable:
            rejected = launch_client(stack, players, 1, port, "inst-1", destination)
            rejected.finish(1)
            rejected.check("GS_CLIENT_CONNECTED ", [])
            prefix = f"GameSprout Player: Game UDP {destination}:{port}: "
            assert any(line.startswith(prefix) for line in rejected.lines), rejected.lines
            assert not select.select([trap], [], [], 0)[0], "Connection fell back to 127.0.0.1"
            print("PASS unreachable game endpoint", next(line for line in rejected.lines if line.startswith(prefix)))
        srv = start_server(port)
        receive(controller, "ready", 1, lease=40)
        client = start_client(stack, players, 1, 100, port, "inst-1", destination)
        client.expect("VIEW 100 -1 0")
        assert receive(controller, "heartbeat", 2, "stop")["players"] == 1
        srv.finish()
        client.finish(1)
        assert any(f"Game UDP {destination}:{port}:" in line for line in client.lines), client.lines
        assert not select.select([trap, tcp, local_tcp], [], [], 0)[0], "Unexpected connection to loopback or TCP"
        print("PASS direct reliable UDP attachment, snapshot, server disconnect and no fallback", destination, port)


class LossyRoute:
    """One isolated UDP route. Never inspect or reconstruct KCP packets."""

    def __init__(self, stack, destination, *, delays_ms=(0,)):
        self.server = destination
        self.client = None
        self.socket = stack.enter_context(socket.socket(socket.AF_INET, socket.SOCK_DGRAM))
        self.socket.bind((LOOPBACK, 0))
        self.port = self.socket.getsockname()[1]
        self.socket.settimeout(.05)
        self.stopping = threading.Event()
        self.retiring = threading.Event()
        self.drop = {"up": threading.Event(), "down": threading.Event()}
        self.dropped = {"up": 0, "down": 0}
        self.duplicate = {"up": threading.Event(), "down": threading.Event()}
        self.duplicated = {"up": 0, "down": 0}
        self.delays_ms = delays_ms
        self.scheduled = {"up": 0, "down": 0}
        self.sent = {"up": 0, "down": 0}
        executor = stack.enter_context(ThreadPoolExecutor(max_workers=1))
        self.worker = executor.submit(self.forward)
        stack.callback(self.close)

    def close(self):
        self.stopping.set()
        self.worker.result(timeout=2)

    def forward(self):
        pending = []
        order = 0
        while not self.stopping.is_set():
            now = time.monotonic()
            while pending and pending[0][0] <= now:
                _, _, direction, target, data = heapq.heappop(pending)
                self.socket.sendto(data, target)
                self.sent[direction] += 1
            wait = min(.05, pending[0][0] - now) if pending else .05
            if not select.select([self.socket], [], [], wait)[0]:
                continue
            try:
                data, source = self.socket.recvfrom(65535)
            except ConnectionResetError as exc:
                # Windows can deliver ICMP Port Unreachable after a queued
                # datagram reached a client which the fixture already stopped.
                # Continue draining its upstream disconnect to the server.
                if self.retiring.is_set() and getattr(exc, "winerror", None) == 10054:
                    continue
                raise
            if source == self.server:
                direction, target = "down", self.client
            else:
                if self.client is None:
                    self.client = source
                assert source == self.client, (source, self.client)
                direction, target = "up", self.server
            if self.drop[direction].is_set():
                self.drop[direction].clear()
                self.dropped[direction] += 1
                continue
            delay = self.delays_ms[self.scheduled[direction] % len(self.delays_ms)]
            self.scheduled[direction] += 1
            due = time.monotonic() + delay / 1000
            order += 1
            heapq.heappush(pending, (due, order, direction, target, data))
            if self.duplicate[direction].is_set():
                self.duplicate[direction].clear()
                self.duplicated[direction] += 1
                order += 1
                heapq.heappush(pending, (due + .003, order, direction, target, data))


def check_views(client, stages):
    """Require every committed view in order, including the complete first view."""
    views = [line.removeprefix("VIEW ") for line in client.lines if line.startswith("VIEW ")]
    assert views[:1] == stages[:1], (client.name, "initial VIEW", stages, views)
    cursor = 1
    for previous, target in zip(stages, stages[1:]):
        # A live page can end between the root and its descendants. Health
        # and owner-visible Gold belong to one root projection and never split.
        old_vitals, old_tree = previous.rsplit(" ", 1)
        vitals, tree = target.rsplit(" ", 1)
        if old_vitals != vitals and old_tree != tree and cursor < len(views):
            if views[cursor] in (f"{vitals} {old_tree}", f"{old_vitals} {tree}"):
                cursor += 1
        assert views[cursor:cursor + 1] == [target], (client.name, "VIEW", target, cursor, views)
        cursor += 1
    assert cursor == len(views), (client.name, "unexpected VIEW", stages, views)


def check_updates(a, b, step, *, late_join):
    a_views = ["100 -1 0", "90 17 1"]
    b_views = ["90 -1 1"] if late_join else ["100 -1 0", "90 -1 1"]

    def verify():
        for client, stages in ((a, a_views), (b, b_views)):
            client.expect("VIEW " + stages[-1])
            check_views(client, stages)

    verify()
    step(2, "80 17 2")
    a_views.append("80 17 2")
    b_views.append("80 -1 2")
    verify()
    step(3, "80 17 2")  # All three attempted changes rejected.
    verify()
    step(4, "80 25 2")
    a_views.append("80 -1 3")
    b_views.append("80 25 3")
    verify()
    step(5, "70 25 2")
    a_views.append("70 -1 1")
    b_views.append("70 -1 1")
    verify()
    step(6, "60 25 2")  # Pure attribute delta without any object tree edit.
    a_views.append("60 -1 1")
    b_views.append("60 -1 1")
    verify()
    for client in (a, b):
        client.child.stdin.write(b"stop\n")
        client.child.stdin.flush()
        client.finish()
        client.check("RULE ", [])
        client.check("STALE ", [])
        connected = next(i for i, line in enumerate(client.lines) if line.startswith("GS_CLIENT_CONNECTED "))
        assert not any(line.startswith("GS_CLIENT_SYNC_PROGRESS ") for line in client.lines[connected:])
    a.check("INITIAL ", ["100 1"])
    b.check("INITIAL ", ["90 1" if late_join else "100 1"])
    check_views(a, a_views)
    check_views(b, b_views)


@contextmanager
def local_server(server, *, bind=None, options=()):
    host = server.parent
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as free:
        free.bind((bind or LOOPBACK, 0))
        port = free.getsockname()[1]
    with http.server.HTTPServer((LOOPBACK, 0), Handler) as controller, ExitStack() as stack:
        controller.timeout = 12
        srv = Process(stack, launch_server(controller, port, server, "b102", cwd=host,
                      options=[*options, "--direct-ipv4=" + bind] if bind else options,
                      listener=dict(host=LOOPBACK, port=port, transport="udp")), "server")
        receive(controller, "ready", 1, lease=40)
        reports, stop = queue.Queue(), threading.Event()
        worker = stack.enter_context(ThreadPoolExecutor(max_workers=1))
        stack.callback(stop.set)
        heartbeats = worker.submit(pump, controller, reports, stop)

        def count(expected):
            # Seat reuse must be confirmed by a fresh heartbeat, never a prior count.
            start = time.monotonic()
            while time.monotonic() < start + 15:
                if heartbeats.done():
                    heartbeats.result()
                try:
                    when, players = reports.get(timeout=.25)
                except queue.Empty:
                    continue
                if when >= start and players == expected:
                    return
            raise AssertionError(f"No running server heartbeat with {expected} players")

        yield stack, srv, port, count
        stop.set()
        heartbeats.result(timeout=15)
        srv.finish()


def simulation_rates(server, players):
    # Use only staged copies. The second client keeps its 60 Hz default and
    # attempts to replace a live 30 Hz player with the same player ID.
    server_path = server.parent / "Game/ProjectSettings.json"
    client_path = (players[0].parent.parent / "Resources" if MAC else players[0].parent) / "Game/ProjectSettings.json"
    originals = {path: path.read_bytes() for path in (server_path, client_path)}
    try:
        for path, data in originals.items():
            document = json.loads(data)
            assert document["Version"] == 4 and document["SimulationHz"] == 60, path
            write_json(path, dict(document, SimulationHz=30))
        with local_server(server) as (stack, srv, port, count):
            srv.expect("SimulationHz=30")
            srv.expect("SERVER_FIXED_HZ 30")
            good = start_client(stack, players, 1, 100, port, "inst-1")
            good.check("SimulationHz=", ["30"])
            good.expect("CLIENT_FIXED_HZ 30")
            count(1)
            wrong = launch_client(stack, players, 2, port, "inst-1", LOOPBACK, player_id=1)
            wrong.finish(1)
            assert any("SIMULATION_HZ_MISMATCH" in line for line in wrong.lines), wrong.lines
            for prefix in ("SimulationHz=", "PhysicsBackend=", "GS_CLIENT_SYNC_PROGRESS ",
                           "GS_CLIENT_CONNECTED ", "INITIAL ", "VIEW ", "CLIENT_FIXED_HZ "):
                wrong.check(prefix, [])
            count(1)
            assert good.child.poll() is None, good.lines
            good.child.stdin.write(b"stop\n")
            good.child.stdin.flush()
            good.finish()
    finally:
        for path, data in originals.items():
            path.write_bytes(data)
    print("PASS 30 Hz admission and mismatched replacement rejected before seat assignment")


def physics_backends(root, server, players):
    # Only the temporary fixture changes its project default. The two hosts
    # must not rewrite it, even on failed admission or after an override.
    paths = list(root.rglob("Game/ProjectSettings.json"))
    assert len(paths) == 3, paths
    originals = {path: path.read_bytes() for path in paths}
    default = DEFAULT_PHYSICS_BACKEND
    alternate = "PhysX" if default == "Jolt" else "Jolt"
    assert all(json.loads(data)["PhysicsBackend"] == default for data in originals.values()), default
    print("PASS platform default", sys.platform, default)
    for backend, other, override in ((default, alternate, False), (alternate, default, True),
                                     (alternate, default, False), (default, alternate, True)):
        if backend == alternate and not override:
            for path, data in originals.items():
                write_json(path, dict(json.loads(data), PhysicsBackend=backend))
        before = {path: path.read_bytes() for path in paths}
        server_args = ["--physics-backend=" + backend] if override else []
        client_args = ["--physics-backend", backend] if override else []
        with local_server(server, options=server_args) as (stack, srv, port, count):
            srv.expect("PhysicsBackend=" + backend)
            wrong = launch_client(stack, players, 1, port, "inst-1", LOOPBACK,
                                  options=["--physics-backend=" + other])
            wrong.finish(1)
            # A rejected hello never reaches resource installation or the
            # ApplyProjectSettings call that activates and reports physics.
            for prefix in ("PhysicsBackend=", "GS_CLIENT_SYNC_PROGRESS ", "GS_CLIENT_CONNECTED ",
                           "INITIAL ", "VIEW ", "RULE ", "STALE "):
                wrong.check(prefix, [])
            assert any("PHYSICS_BACKEND_MISMATCH" in line for line in wrong.lines), wrong.lines
            count(0)
            clients = []
            for seat in (1, 2):
                client = launch_client(stack, players, seat, port, "inst-1", LOOPBACK, options=client_args)
                clients.append(client)
                client.expect(f"GS_CLIENT_CONNECTED {seat} inst-1")
                client.expect("INITIAL 100 1")
                client.check("PhysicsBackend=", [backend])
            count(2)
            for client in clients:
                client.child.stdin.write(b"stop\n")
                client.child.stdin.flush()
            for client in clients:
                client.finish()
        assert all(path.read_bytes() == data for path, data in before.items())
        print("PASS physics backend", backend, "override" if override else "project",
              "mismatch rejected, seat reused, two clients admitted, settings unchanged")


def run(root, args, logic):
    server, players = prepare_packages(root, args, logic)
    if args.physics_backends:
        return physics_backends(root, server, players)
    check_interrupted_join(players)
    simulation_rates(server, players)
    if sys.platform == "win32":
        direct_connection(server, players)
        # Only the game listener is wildcard. The control protocol is still
        # loopback and the two clients dial distinct, concrete destinations.
        with local_server(server, bind="0.0.0.0") as (stack, srv, port, count):
            for seat, target in enumerate((LOOPBACK, "127.0.0.2"), 1):
                client = start_client(stack, players, seat, 100, port, "inst-1", target)
                client.expect("VIEW 100 -1 0")
            count(2)
            print("PASS wildcard game listener, concrete destinations and two admitted clients")
    host = server.parent
    with local_server(server) as (stack, srv, port, count):
        srv.expect("RULE 0 100 0 0")
        srv.expect("SERVER_FIXED_HZ 60")

        def step(number, values):
            (host / "rule-step.txt").write_text(str(number), encoding="ascii")
            srv.expect(f"RULE {number} {values}")

        route = LossyRoute(stack, (LOOPBACK, port))
        # Lose the first upstream datagram, then one in each direction after
        # admission. The same world updates and exactly-once assertions apply.
        route.drop["up"].set()
        a = start_client(stack, players, 1, 100, route.port, "inst-1")
        a.expect("CLIENT_FIXED_HZ 60")
        assert route.dropped["up"] == 1
        for gate in route.drop.values():
            gate.set()
        a.expect("VIEW 100 -1 0")
        step(1, "90 17 1")
        a.expect("VIEW 90 17 1")
        b = start_client(stack, players, 2, 90, port, "inst-1")
        b.expect("VIEW 90 -1 1")
        assert len({p.child.pid for p in (srv, a, b)}) == 3
        count(2)
        check_updates(a, b, step, late_join=True)
        assert route.dropped == {"up": 2, "down": 1}, route.dropped
        print("PASS reliable UDP through packet loss", route.sent, route.dropped)
    srv.check("VIEW ", [])
    srv.check("INITIAL ", [])
    print("PASS real server and two Players, late join, owner changes, rollback, subtree and Health deltas")


def remove_test_tree(work):
    # The process stacks have reaped all children. Windows may still hold an
    # executable briefly. Retry only access/sharing violations for up to 3.15 s.
    for attempt in range(7):
        try:
            info = work.lstat()
            if stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
                raise RuntimeError(f"Refusing to clean a linked test root: {work}")
            shutil.rmtree(work)  # Do not follow nested symlinks or Windows junctions.
            return
        except OSError as error:
            if attempt == 6 or getattr(error, "winerror", None) not in (5, 32):
                raise
            time.sleep(.05 * 2**attempt)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--physics-backends", action="store_true", help="Require a Jolt + PhysX CPU build")
    for arg in ("server", "player", "fixture"):
        parser.add_argument("--" + arg, type=Path, required=True)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--compiler", type=Path)
    source.add_argument("--logic", type=Path)
    arguments = parser.parse_args()
    work = Path(tempfile.mkdtemp(prefix="gp-")).absolute()
    try:
        run(work, arguments, arguments.logic or compile_project(work / "p", arguments.compiler.resolve()))
    finally:
        remove_test_tree(work)

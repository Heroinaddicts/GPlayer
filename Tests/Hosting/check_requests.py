"""Drive only test clicks and actor positioning, observe real GameLogic state on each process."""
import argparse
from contextlib import ExitStack
from pathlib import Path
import tempfile
import time

from check_replication import compile_project, local_server, prepare_packages, start_client


def until(read, predicate):
    deadline = time.monotonic() + 15
    while True:
        value = read()
        if predicate(value):
            return value
        if time.monotonic() > deadline:
            raise AssertionError(("timeout", value))
        time.sleep(.025)


def exercise_requests(allocation, folder, players):
    info = allocation.wait("Ready")
    endpoint = info["endpoint"]
    assert endpoint["transport"] == "udp" and endpoint["host"] == "127.0.0.1"
    directory, = (folder / "state").glob("launch-*")

    def count(n):
        until(allocation.get, lambda data: data["state"] == "Ready" and data["players"] == n)
        print("Hosting players", n, flush=True)

    exercise_gate(directory, players, endpoint["port"], info["instanceId"], count)


def exercise_gate(directory, players, port, instance, count):
    def trace():
        try:
            return (directory / "gate.log").read_text(encoding="ascii").splitlines()
        except (PermissionError, FileNotFoundError):
            return []

    def join(index, opened=0):
        client = start_client(stack, players, index, opened, port, instance)
        client.expect("CONTROL")
        return client

    def click(index, n, key):
        # Reopening a file currently being read on Windows can fail. Publish each
        # complete command with a rename and retry transient sharing conflicts.
        dest = players[index - 1].parent / "click.txt"
        staged = dest.with_suffix(".next")
        staged.write_text(f"{n} {key}", encoding="ascii")

        def publish():
            try:
                staged.replace(dest)
                return True
            except PermissionError:
                return False

        until(publish, bool)

    def stop(client):
        client.child.stdin.write(b"stop\n")
        client.child.stdin.flush()
        client.finish()
        client.check("NOT QUEUED ", [])

    with ExitStack() as stack:
        a, b = join(1), join(2)
        assert a.child.pid != b.child.pid
        count(2)
        for client in (a, b):
            client.expect("GATE 0 0")
        click(2, 1, 7)
        b.expect("REPLY 1 TooFar")
        (directory / "approach").touch()
        until(trace, lambda lines: "NEAR" in lines)
        failures = ["1 WrongKey", "2 State rejected", "3 Handler exception"]
        for n, reply in enumerate(failures, 1):
            click(1, n, n)
            a.expect("REPLY " + reply)
        for client in (a, b):
            client.check("GATE ", ["0 0"])

        # Submit both clicks without waiting for either answer. No assumed winner.
        click(1, 4, 7)
        click(2, 2, 7)
        until(lambda: a.lines, lambda lines: any(s.startswith("GATE 1 ") for s in lines))
        winner = int(next(s.split()[-1] for s in a.lines if s.startswith("GATE 1 ")))
        assert winner in (1, 2)
        opened = f"1 {winner}"
        first, second = ("OK", "AlreadyOpen") if winner == 1 else ("AlreadyOpen", "OK")
        a.expect(f"REPLY 4 {first}")
        b.expect(f"REPLY 2 {second}")
        b.expect("GATE " + opened)

        c = join(3, 1)
        count(3)
        c.expect("GATE " + opened)
        c.check("REPLY ", [])
        click(3, 1, 7)
        c.expect("REPLY 1 AlreadyOpen")
        stop(b)
        count(2)
        (players[1].parent / "click.txt").unlink()
        replacement = join(2, 1)
        count(3)
        replacement.expect("GATE " + opened)
        replacement.check("REPLY ", [])
        # Reuse the first click number on a new connection. It must resolve
        # against current state, never the old seat's cached TooFar result.
        click(2, 1, 7)
        replacement.expect("REPLY 1 AlreadyOpen")
        for client in (a, c, replacement):
            stop(client)
        for client in (a, b):
            client.check("INITIAL ", ["0 1"])
            client.check("GATE ", ["0 0", opened])
            client.check("OPEN ", ["EVENT"])
        for client in (c, replacement):
            client.check("INITIAL ", ["1 1"])
            client.check("GATE ", [opened])
            client.check("OPEN ", [])
        a.check("REPLY ", failures + [f"4 {first}"])
        b.check("REPLY ", ["1 TooFar", f"2 {second}"])
        c.check("REPLY ", ["1 AlreadyOpen"])
        replacement.check("REPLY ", ["1 AlreadyOpen"])
        records = trace()
        print("server gate", records, flush=True)
        assert records == ["TRY 2 7 0 0 0", "NEAR", "TRY 1 1 0 0 0", "TRY 1 2 0 0 0",
                           "TRY 1 3 0 0 0", f"TRY {winner} 7 0 0 0",
                           f"TRY {3 - winner} 7 1 {winner} 1", f"TRY 3 7 1 {winner} 1",
                           f"TRY 2 7 1 {winner} 1"], records


def run_local(root, args):
    logic = compile_project(root / "p", args.compiler, Path(__file__).parent / "Requests")
    server, players = prepare_packages(root, args, logic, clients=("a", "b", "c"))
    with local_server(server) as (_, _, port, count):
        exercise_gate(server.parent, players, port, "inst-1", count)
    print("PASS local server, three headless Players, gate requests and seat reuse")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for arg in ("server", "player", "fixture", "compiler"):
        parser.add_argument("--" + arg, type=lambda value: Path(value).resolve(strict=True), required=True)
    with tempfile.TemporaryDirectory(prefix="gs-gate-") as folder:
        run_local(Path(folder).resolve(), parser.parse_args())

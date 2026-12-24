"""Two actual headless clients, per-connection clocks and commands on lossy ordered links."""
import argparse
from pathlib import Path
import tempfile

from check_replication import (LOOPBACK, LossyRoute, compile_project, launch_client,
                               local_server, prepare_packages)


def disturb(route):
    # Arm only after the client has a valid remote pose and clock.
    for direction in ("up", "down"):
        route.drop[direction].set()
        route.duplicate[direction].set()


def finish(route, client, seat, signals):
    route.retiring.set()
    client.child.stdin.write(b"stop\n")
    client.child.stdin.flush()
    client.finish()
    client.check("SIGNAL ", [f"{seat} {target}" for target in signals])
    client.check("DONE ", [f"{seat} 12 {len(signals)}"])


def run(root, args, logic):
    server, players = prepare_packages(root, args, logic)
    with local_server(server) as (stack, srv, port, count):
        def launch(seat, delays):
            route = LossyRoute(stack, (LOOPBACK, port), delays_ms=delays)
            client = launch_client(stack, players, seat, route.port, "inst-1", LOOPBACK)
            client.expect(f"GS_CLIENT_CONNECTED {seat} inst-1")
            return route, client

        r1, a = launch(1, (8, 17, 11, 23))
        r2, b = launch(2, (32, 55, 41, 37))
        a.expect("READY 1")
        b.expect("READY 2")
        count(2)
        assert len({proc.child.pid for proc in (srv, a, b)}) == 3
        for route in (r1, r2):
            disturb(route)
        for player in players:
            (player.parent / "turn.txt").write_text("4", encoding="ascii")
        a.expect("DONE 1 12 4")
        b.expect("DONE 2 12 4")
        finish(r2, b, 2, [2, 0, 0, -1])
        count(1)
        # Reuse the seat, not the connection or script instance. A fresh
        # display must not observe the old events, clock, or submitted state.
        turn = players[1].parent / "turn.txt"
        turn.unlink()
        r3, replacement = launch(2, (21, 39, 28, 40))
        replacement.expect("READY 2")
        count(2)
        disturb(r3)
        turn.write_text("1", encoding="ascii")
        replacement.expect("DONE 2 12 1")
        finish(r3, replacement, 2, [2])
        finish(r1, a, 1, [1, 0, 0, -1])
        for route in (r1, r2, r3):
            assert route.dropped == route.duplicated == {"up": 1, "down": 1}, (
                route.dropped, route.duplicated)
            print("PASS scheduled delay per datagram (ms)", route.delays_ms, "sent", route.sent,
                  "dropped", route.dropped, "duplicated", route.duplicated)
    authority = [line.split()[1:] for line in srv.lines if line.startswith("AUTHORITY ")]
    assert sorted(int(row[0]) for row in authority) == [1, 2, 2], authority
    assert len({row[1] for row in authority if row[0] == "2"}) == 2, authority
    assert all(float(row[2]) > 0 for row in authority), authority
    print("PASS authority [seat, generation, measured RTT ms]", authority)
    print("PASS paired transitions, authoritative results, exact remote sampling, private, two identical broadcasts,"
          " object events and seat reuse over reliable UDP")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for arg in ("server", "player", "fixture"):
        parser.add_argument("--" + arg, type=Path, required=True)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--compiler", type=Path)
    source.add_argument("--logic", type=Path)
    options = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="gs-timeline-") as folder:
        work = Path(folder).resolve()
        script = options.logic or compile_project(work / "project", options.compiler.resolve(),
                                                  Path(__file__).parent / "Timeline")
        run(work, options, script)

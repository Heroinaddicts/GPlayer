"""Exercise independent local scenes and player messages through a private GameSproutHosting controller."""
import argparse
from contextlib import ExitStack
from pathlib import Path
import platform
import subprocess
import sys
import tempfile
import time

from check_replication import (check_updates, compile_project, prepare_packages, start_client, write_json)


def wait_for_report(directory, expected):
    until = time.monotonic() + 12
    while True:
        try:
            lines = (directory / "rule-reports.txt").read_text(encoding="ascii").splitlines()
        except (FileNotFoundError, PermissionError):
            lines = []
        if expected in lines:
            print("server RULE", expected, flush=True)
            return
        if time.monotonic() >= until:
            raise AssertionError(("server report", expected, lines))
        time.sleep(.02)


def exercise(allocation, folder, players):
    snapshot = allocation.wait("Ready")
    endpoint = snapshot["endpoint"]
    assert endpoint["transport"] == "udp" and endpoint["host"] == "127.0.0.1", endpoint
    print("Hosting Ready", snapshot["instanceId"], endpoint, flush=True)
    # This private controller owns exactly one launch. No project directory is used.
    directory, = (folder / "state").glob("launch-*")
    wait_for_report(directory, "0")

    def step(number):
        (directory / "rule-step.txt").write_text(str(number), encoding="ascii")
        wait_for_report(directory, str(number))

    with ExitStack() as stack:
        a, b = [start_client(stack, players, i, endpoint["port"], snapshot["instanceId"])
                for i in (1, 2)]
        assert a.child.pid != b.child.pid
        for client in (a, b):
            client.expect("CLIENT_FIXED_HZ 60")
        end = time.monotonic() + 16
        while True:
            live = allocation.get()
            if live["state"] != "Ready" or time.monotonic() >= end:
                raise AssertionError(("two players not reported", live["state"], live["players"]))
            if live["players"] == 2:
                break
            time.sleep(.1)
        print("Hosting players", live["players"], flush=True)
        step(1)
        a.expect("LOCAL 1")
        b.expect("LOCAL 1")
        check_updates(a, b, step, late_join=False)


def run(root, args):
    # Reuse the independent Hosting repository's test client and process cleanup.
    sys.path.insert(0, str(args.hosting / "tests"))
    import server_bundle as svc

    server, players = prepare_packages(root, args, compile_project(root / "p", args.compiler))
    digest = subprocess.check_output([args.digest, server.parent], text=True, timeout=30,
                                     creationflags=subprocess.CREATE_NO_WINDOW).strip()
    arch = {"AMD64": "amd64", "ARM64": "arm64"}[platform.machine().upper()]
    profile = dict(profileId="encounter", maxPlayers=len(players), cpuMillis=1000, memoryMiB=1024,
                   arguments=["--hosted"], transport="udp", contextKeys=["sessionRef"])
    manifest = root / "HostingBuild.json"
    write_json(manifest, dict(buildId="b102", hostProtocol=1, platform="windows-" + arch,
                              root=server.parent.name, entrypoint=server.name,
                              packageDigest=digest, profiles=[profile]))
    folder = root / "control"
    folder.mkdir()
    token, env = svc.prepare(folder, args.bundle, manifest, profile)
    with svc.control(folder, token, env) as (client, _):
        body = svc.request(profile["profileId"])
        allocation = svc.Allocation(client, body, client.call(svc.ALLOC, body, (202,))[1])
        try:
            exercise(allocation, folder, players)
            allocation.finish("Released")
        finally:
            allocation.cleanup()
    print("PASS Hosting Released,", "both clients retained their local startup scenes")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for arg in ("server", "player", "fixture", "compiler", "hosting", "bundle", "digest"):
        parser.add_argument("--" + arg, type=lambda value: Path(value).resolve(strict=True), required=True)
    options = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="gs-live-") as path:
        run(Path(path).resolve(), options)

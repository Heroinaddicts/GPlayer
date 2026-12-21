"""Build a disposable GameLogic and run one offline, headless Player to completion."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from check_replication import compile_project
from package_layout import NO_WINDOW, stage


def prepare_player(root, args):
    logic = compile_project(root / "Project", args.compiler, HERE)
    target = root / "Fixture"
    target.mkdir()
    # --replication selects a scene with both authored scripts, not a launch mode.
    subprocess.run([args.fixture, target, "--replication"], cwd=target, check=True,
                   timeout=10, creationflags=NO_WINDOW)
    return stage(root / "Player", args.player, logic, game=target / "Game")


def run(player):
    result = subprocess.run([player, "--headless", "--frames=120"], cwd=player.parent, timeout=30,
                            creationflags=NO_WINDOW, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    output = result.stdout.decode(errors="replace")
    print(output, end="")
    result.check_returncode()
    if "GS_CLIENT_CONNECTED" in output or "Cannot stop gameplay" in output:
        raise AssertionError("Unexpected multiplayer connection or shutdown failure")
    # Scripts may report exceptions as Runtime events without failing the executable.
    # Require the entire ordered trace, including both releases and no late delivery.
    observed = [line[4:] for line in output.splitlines() if line.startswith("GSQ ")]
    expected = [
        "standalone", "sent reject", "handled reject", "reply TooFar",
        "sent invalid", "handled invalid", "reply State rejected",
        "sent exception", "handled exception", "reply Handler exception", "view closed 0",
        "sent accept", "handled accept", "committed both fields", "reply accepted", "view open 1",
        "sent unhandled", "unhandled", "queued destroy", "released child", "queued stop", "released root",
    ]
    if observed != expected:
        raise AssertionError(f"Expected {expected}, got {observed}")
    print("PASS standalone deferred requests, atomic state, missing handler, destruction and stop")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("player", "fixture", "compiler"):
        parser.add_argument("--" + option, required=True, type=lambda text: Path(text).resolve(strict=True))
    arguments = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="gs-standalone-requests-") as directory:
        run(prepare_player(Path(directory), arguments))

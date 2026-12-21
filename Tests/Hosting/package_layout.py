"""Stage native test packages in an isolated directory, preserving execute permissions."""
from pathlib import Path
import json
import shutil
import subprocess
import sys

MAC = sys.platform == "darwin"
LINUX = sys.platform == "linux"
DEFAULT_PHYSICS_BACKEND = "Jolt" if MAC else "PhysX"
NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)
LOGIC = "libGameLogic.so" if LINUX else "libGameLogic.dylib" if MAC else "GameLogic.dll"
RUNTIME = "libGRuntime.so" if LINUX else "libGRuntime.dylib" if MAC else "GRuntime.dll"
SDL = "libSDL3.0.dylib" if MAC else "SDL3.dll"
GRHI = "libGRHI.dylib" if MAC else "GRHI.dll"


def stage(directory: Path, exe: Path, logic: Path, *, game=None):
    binary = resources = directory
    if MAC and game is not None:
        contents = directory / "GPlayer.app/Contents"
        contents.mkdir(parents=True)
        shutil.copy2(exe.parent.parent / "Info.plist", contents)
        binary = contents / "MacOS"
        resources = contents / "Resources"
    binary.mkdir(parents=True, exist_ok=True)
    for name in (exe.name, RUNTIME, GRHI, SDL):
        shutil.copy2(exe.parent / name, binary)
    shutil.copy2(logic, binary / LOGIC)
    if game is not None:
        shutil.copytree(game, resources / "Game", ignore=shutil.ignore_patterns("Server.json"))
        manifest = resources / "Game/Player.json"
        config = json.loads(manifest.read_bytes())
        config["Headless"] = False
        manifest.write_text(json.dumps(config), encoding="utf-8")
    return binary / exe.name

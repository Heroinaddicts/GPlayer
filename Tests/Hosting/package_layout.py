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


def client_manifest(server, *, scene_mesh=None):
    """Only clients carry the direct dependency graph of these test assets."""
    if server["Headless"] is not True or any("Dependencies" in a for a in server["Artifacts"]):
        raise ValueError("Expected a headless package without client dependencies")
    client = dict(server, Headless=False, Artifacts=[])
    for item in server["Artifacts"]:
        ref = {key: item[key] for key in ("Guid", "LocalID")}
        deps = [dict(scene_mesh)] if scene_mesh and ref in server["Scenes"] else []
        client["Artifacts"].append(dict(item, Dependencies=deps))
    return client


def stage(directory: Path, exe: Path, logic: Path, *, game=None, scene_mesh=None):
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
        config = client_manifest(json.loads(manifest.read_bytes()), scene_mesh=scene_mesh)
        manifest.write_text(json.dumps(config), encoding="utf-8")
    return binary / exe.name

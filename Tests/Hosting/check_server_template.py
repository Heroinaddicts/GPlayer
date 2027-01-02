"""Exercise the Linux template installer with small real ELF files, without building the engine."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


def fixtures(root):
    player = Path(__file__).resolve().parents[2]
    source = player.parent
    shutil.copytree(source / "GRuntime/Api", root / "GRuntime/Api")
    for name in ("GPlayer/Platforms/Linux/BuildServerTemplate.cmake",
                 "GPlayer/Platforms/Linux/CheckServerMarkers.cmake",
                 "GPlayer/Platforms/Linux/ReplicationWire.cpp", "GPlayer/Api/ReplicationWire.h",
                 "Tools/LinuxFrameworkVersion.cmake", "GameSproutFramework/Api/GameSproutFramework/ConfigData.hpp",
                 "GameSproutFramework/Api/GameSproutFramework/FrameworkApi.h"):
        (root / name).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source / name, root / name)

    assert (player / "Server/ServerMain.cpp").read_text().count("GSF_EMBED_FRAMEWORK_VERSION();") == 1
    assert (player / "CMakeLists.txt").read_text().count("Platforms/Linux/ReplicationWire.cpp") == 1
    (root / "GRuntime/runtime.cpp").write_text("const char* sample() { return PHYSICS_SELECTION; }\n")
    (root / "GRuntime/CMakeLists.txt").write_text("""
cmake_minimum_required(VERSION 3.24)
project(TemplateRuntime LANGUAGES CXX)
if(NOT GAMESPROUT_SDK_DIRECTORY STREQUAL "${CMAKE_CURRENT_BINARY_DIR}/sdk" OR
   NOT GRUNTIME_OUTPUT_DIRECTORY STREQUAL GAMESPROUT_SDK_DIRECTORY)
    message(FATAL_ERROR "Template Runtime must use the private target SDK")
endif()
add_library(GRuntime SHARED runtime.cpp)
target_compile_definitions(GRuntime PRIVATE
    PHYSICS_SELECTION="physics=${GPHYSICS_ENABLE_JOLT}/${GPHYSICS_ENABLE_PHYSX}")
set_target_properties(GRuntime PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${GRUNTIME_OUTPUT_DIRECTORY}")
""")
    (root / "GPlayer/CMakeLists.txt").write_text("""
cmake_minimum_required(VERSION 3.24)
project(TemplateServer LANGUAGES CXX)
get_filename_component(expected_sdk "${CMAKE_CURRENT_BINARY_DIR}/../Runtime/sdk" ABSOLUTE)
if(NOT GAMESPROUT_SDK_DIRECTORY STREQUAL expected_sdk OR
   NOT GRUNTIME_BINARY_DIRECTORY STREQUAL expected_sdk)
    message(FATAL_ERROR "Template server must consume the same private target SDK")
endif()
add_executable(GameSproutServer main.cpp)
include("${CMAKE_CURRENT_SOURCE_DIR}/emit.cmake")
if(EMIT_SERVER_WIRE)
    target_sources(GameSproutServer PRIVATE Platforms/Linux/ReplicationWire.cpp)
endif()
target_compile_features(GameSproutServer PRIVATE cxx_std_20)
target_include_directories(GameSproutServer PRIVATE ../GameSproutFramework/Api ../GRuntime/Api)
target_link_options(GameSproutServer PRIVATE -Wl,--gc-sections)
configure_file("${GRUNTIME_BINARY_DIRECTORY}/libGRuntime.so"
               "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/libGRuntime.so" COPYONLY)
""")


def check(root):
    fixtures(root)
    build, out = root / "build", root / "output"
    installer = root / "GPlayer/Platforms/Linux/BuildServerTemplate.cmake"
    api = root / "GameSproutFramework/Api/GameSproutFramework/FrameworkApi.h"
    header = api.read_text()
    literal = re.search(r"\bFrameworkModuleVersion\s*=\s*(\d+)u\s*;", header)
    version = int(literal[1])
    assert version == 7
    next_version = version + 1 if version < 0xffffffff else version - 1
    marker = f"GSFRWK:{version:010d}!\0".encode("ascii")
    changed = f"GSFRWK:{next_version:010d}!\0".encode("ascii")
    wire_api = root / "GPlayer/Api/ReplicationWire.h"
    wire_header = wire_api.read_text()
    wire_literal = re.search(r'#define\s+GPLAYER_REPLICATION_WIRE_TAG\s+"GS\.REPL\.(\d+)"', wire_header)
    wire = f"GS.REPL.{wire_literal[1]}\0".encode("ascii")
    assert wire == b"GS.REPL.9\0"
    config_api = api.with_name("ConfigData.hpp")
    config = b"GFramework.ConfigData.1\0"
    names = {"GameSproutServer", "libGRuntime.so"}

    def contents():
        return {item.name: item.read_bytes() for item in out.iterdir()} if out.exists() else {}

    def run(label, declaration, error=None, *, options=(), selection="ON/ON", emit_wire=True):
        before = contents()
        (root / "GPlayer/emit.cmake").write_text("set(EMIT_SERVER_WIRE " + ("ON" if emit_wire else "OFF") + ")\n")
        (root / "GPlayer/main.cpp").write_text(declaration + "\nint main() { return 0; }\n")
        result = subprocess.run(["cmake", f"-DBUILD_DIRECTORY={build}", f"-DOUTPUT_DIRECTORY={out}",
                                 *options, "-P", installer], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, timeout=60)
        if error:
            assert result.returncode and error in result.stdout, result.stdout
            assert before == contents(), "Invalid candidate changed installed template"
        else:
            assert result.returncode == 0 and contents().keys() == names, result.stdout
            assert ("physics=" + selection + "\0").encode() in contents()["libGRuntime.so"], result.stdout
        print("PASS", label)

    def fake(data, kind="const", section=".gsframework", name="example"):
        octets = ", ".join(map(str, data))
        return (f'[[gnu::used, gnu::retain, gnu::section("{section}")]] '
                f'{kind} char {name}[] = {{{octets}}};')

    run("marker elsewhere in ELF", fake(marker, section=".decoy"), "exactly one .gsframework", emit_wire=False)
    out.mkdir()
    for name in names:
        shutil.copyfile(build / "Stripped" / name, out / name)
    run("wrong version", fake(changed), "Incorrect .gsframework")
    run("nonzero terminator", fake(marker[:-1] + b"x"), "Incorrect .gsframework")
    run("repeated marker", fake(marker * 2), "19-byte read-only")
    run("writable section", fake(marker, kind=""), "19-byte read-only")
    run("extra terminator", fake(marker + b"\0"), "19-byte read-only")
    declaration = "#include <GameSproutFramework/FrameworkApi.h>\nGSF_EMBED_FRAMEWORK_VERSION();"
    run("missing wire section", declaration, "exactly one .gswire", emit_wire=False)
    for label, payload, kind, message in (
        ("old wire", b"GS.REPL.2\0", "const", "Incorrect .gswire"),
        ("nonzero wire terminator", wire[:-1] + b"x", "const", "Incorrect .gswire"),
        ("repeated wire", wire * 2, "const", "10-byte read-only"),
        ("writable wire", wire, "", "10-byte read-only"),
    ):
        run(label, declaration + "\n" + fake(payload, kind, ".gswire"), message, emit_wire=False)
    both = declaration + "\n" + fake(wire, section=".gswire", name="wire") + "\n"
    run("service string outside section", both + fake(config, section=".decoy"),
        "exactly one .gsconfig", emit_wire=False)
    for label, payload, kind, message in (
        ("wrong service", b"GFramework.ConfigData.9\0", "const", "Incorrect .gsconfig"),
        ("nonzero service terminator", config[:-1] + b"x", "const", "Incorrect .gsconfig"),
        ("repeated service", config * 2, "const", "24-byte read-only"),
        ("writable service", config, "", "24-byte read-only"),
    ):
        run(label, both + fake(payload, kind, ".gsconfig"), message, emit_wire=False)
    run("replace old unmarked pair", declaration)
    assert all(tag in contents()["GameSproutServer"] for tag in (marker, wire, config))
    run("previous GS.REPL.8 wire cannot replace the current pair",
        declaration + "\n" + fake(b"GS.REPL.8\0", section=".gswire"), "Incorrect .gswire", emit_wire=False)
    jolt, physx = root / "Jolt source", root / "PhysX source"
    for path in (jolt / "Build/CMakeLists.txt", physx / "physx/include/foundation/PxPhysicsVersion.h"):
        path.parent.mkdir(parents=True)
        path.touch()
    jolt_key = "FETCHCONTENT_SOURCE_DIR_GAMESPROUT_JOLT"
    physx_key = "FETCHCONTENT_SOURCE_DIR_GAMESPROUT_PHYSX"
    sources = [f"-D{jolt_key}={jolt}", f"-D{physx_key}={physx}"]
    no_jolt, no_physx = "-DGPHYSICS_ENABLE_JOLT=OFF", "-DGPHYSICS_ENABLE_PHYSX=OFF"
    cache = build / "Runtime/CMakeCache.txt"
    run("local Jolt and PhysX sources", declaration, options=sources)
    assert f"{jolt_key}:PATH={jolt}" in cache.read_text()
    assert f"{physx_key}:PATH={physx}" in cache.read_text()
    run("Jolt only", declaration, options=[*sources, no_physx], selection="ON/OFF")
    assert physx_key not in cache.read_text()
    run("PhysX only", declaration, options=[*sources, no_jolt], selection="OFF/ON")
    assert jolt_key not in cache.read_text()
    run("reject empty selection", declaration, "at least one physics backend", options=[no_jolt, no_physx])
    run("reject nested PhysX root", declaration, physx_key, options=[f"-D{physx_key}={physx}/physx"])
    run("restore both defaults on the same cache", declaration)
    assert jolt_key not in cache.read_text() and physx_key not in cache.read_text()
    # Change only the header in this private copy. The producer and verifier
    # must both pick up the new version without another release constant.
    api.write_text(header[:literal.start(1)] + str(next_version) + header[literal.end(1):])
    run("version from SDK header", declaration)
    assert changed in contents()["GameSproutServer"]
    next_wire = str(int(wire_literal[1]) + 1)
    wire_api.write_text(wire_header[:wire_literal.start(1)] + next_wire + wire_header[wire_literal.end(1):])
    run("wire version from host header", declaration)
    assert f"GS.REPL.{next_wire}\0".encode("ascii") in contents()["GameSproutServer"]
    assert changed in contents()["GameSproutServer"]
    config_api.write_text(config_api.read_text().replace("GFramework.ConfigData.1", "GFramework.ConfigData.2"))
    run("service name from config header", declaration)
    assert b"GFramework.ConfigData.2\0" in contents()["GameSproutServer"]


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="gs-marker-") as folder:
        check(Path(folder).resolve())

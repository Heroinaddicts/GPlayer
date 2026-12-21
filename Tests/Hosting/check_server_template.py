"""Exercise the Linux template installer with small real ELF files, without building the engine."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


def fixtures(root):
    player = Path(__file__).resolve().parents[2]
    source = player.parent
    for name in ("GPlayer/Platforms/Linux/BuildServerTemplate.cmake",
                 "Tools/LinuxReplicationVersion.cmake", "GRuntime/Api/RuntimeTypeVisibility.h",
                 "GameSproutFramework/Api/GameSproutFramework/ReplicationApi.h",
                 "GameSproutFramework/Api/GameSproutFramework/Schema.h"):
        (root / name).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source / name, root / name)

    assert (player / "Server/ServerMain.cpp").read_text().count("GSF_EMBED_REPLICATION_VERSION();") == 1
    (root / "GRuntime/runtime.cpp").write_text("int sample() { return 0; }\n")
    (root / "GRuntime/CMakeLists.txt").write_text("""
cmake_minimum_required(VERSION 3.24)
project(TemplateRuntime LANGUAGES CXX)
add_library(GRuntime SHARED runtime.cpp)
set_target_properties(GRuntime PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${GRUNTIME_OUTPUT_DIRECTORY}")
""")
    (root / "GPlayer/CMakeLists.txt").write_text("""
cmake_minimum_required(VERSION 3.24)
project(TemplateServer LANGUAGES CXX)
add_executable(GameSproutServer main.cpp)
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
    api = root / "GameSproutFramework/Api/GameSproutFramework/ReplicationApi.h"
    header = api.read_text()
    literal = re.search(r"\bReplicationModuleVersion\s*=\s*(\d+)u\s*;", header)
    version = int(literal[1])
    next_version = version + 1 if version < 0xffffffff else version - 1
    marker = f"GSREPL:{version:010d}!\0".encode("ascii")
    changed = f"GSREPL:{next_version:010d}!\0".encode("ascii")
    names = {"GameSproutServer", "libGRuntime.so"}

    def contents():
        return {item.name: item.read_bytes() for item in out.iterdir()} if out.exists() else {}

    def run(label, declaration, error=None):
        before = contents()
        (root / "GPlayer/main.cpp").write_text(declaration + "\nint main() { return 0; }\n")
        result = subprocess.run(["cmake", f"-DBUILD_DIRECTORY={build}", f"-DOUTPUT_DIRECTORY={out}",
                                 "-P", installer], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, timeout=60)
        if error:
            assert result.returncode and error in result.stdout, result.stdout
            assert before == contents(), "Invalid candidate changed installed template"
        else:
            assert result.returncode == 0 and contents().keys() == names, result.stdout
        print("PASS", label)

    def fake(data, kind="const", section=".gsrepl"):
        octets = ", ".join(map(str, data))
        return (f'[[gnu::used, gnu::retain, gnu::section("{section}")]] '
                f'{kind} char example[] = {{{octets}}};')

    run("marker elsewhere in ELF", fake(marker, section=".decoy"), "exactly one .gsrepl")
    out.mkdir()
    for name in names:
        shutil.copyfile(build / "Stripped" / name, out / name)
    run("wrong version", fake(changed), "Incorrect .gsrepl")
    run("nonzero terminator", fake(marker[:-1] + b"x"), "Incorrect .gsrepl")
    run("repeated marker", fake(marker * 2), "19-byte read-only")
    run("writable section", fake(marker, kind=""), "19-byte read-only")
    run("extra terminator", fake(marker + b"\0"), "19-byte read-only")
    declaration = "#include <GameSproutFramework/ReplicationApi.h>\nGSF_EMBED_REPLICATION_VERSION();"
    run("replace old unmarked pair", declaration)
    assert marker in contents()["GameSproutServer"]
    # Change only the header in this private copy. The producer and verifier
    # must both pick up the new version without another release constant.
    api.write_text(header[:literal.start(1)] + str(next_version) + header[literal.end(1):])
    run("version from SDK header", declaration)
    assert changed in contents()["GameSproutServer"]


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="gs-marker-") as folder:
        check(Path(folder).resolve())

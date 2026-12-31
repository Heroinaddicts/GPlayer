#include "../../Client/LocalMultiplayer.h"
#include "../../PackagedGameLogic.h"
#if defined(__APPLE__)
#include "../../Platforms/macOS/GameLogic.h"
#endif
#include <iostream>
#include <unistd.h>

namespace {
void* OpenLogic(const char* path) {
#if defined(__APPLE__)
    return GPlayer::OpenMacGameLogic(path);
#else
    return dlopen(path, RTLD_NOW | RTLD_LOCAL);
#endif
}

bool CheckPipe(void* library, std::string_view tail, bool valid) {
    int ends[2];
    if (pipe(ends) || dup2(ends[0], STDIN_FILENO) < 0) return false;
    if (ends[0] != STDIN_FILENO) close(ends[0]);

    GPlayer::LocalMultiplayer client;
    GameSproutHost::ClientHostLaunch launch;
    launch.Transport = "udp";
    bool stop = false;
    std::string error;
    if (!client.Resolve(library, launch, error) || !client.UsesFramework() ||
        !client.PollStop(stop, error) || stop ||
        write(ends[1], "st", 2) != 2 || !client.PollStop(stop, error) || stop) {
        std::cerr << "Failed to initialize client or buffer partial command: " << error << '\n';
        return false;
    }
    if (!tail.empty() && write(ends[1], tail.data(), tail.size()) != static_cast<ssize_t>(tail.size())) return false;
    close(ends[1]);
    const bool ok = client.PollStop(stop, error);
    return ok == valid && stop == valid && error.empty() == valid;
}
}

int main(int argc, char** argv) {
    if (argc == 3) {
        using namespace GPlayer;
        void* wrapper = OpenLogic(argv[1]);
        void* dependency = OpenLogic(argv[2]);
        if (!wrapper || !dependency) return 1;
        // A plain Linux dlsym on the wrapper would find a valid script table
        // in the dependency. Exercise the same lookup as both real hosts.
        const bool own = ReadPackagedGameLogic(dependency) &&
                         ResolveMultiplayerDriver(dependency, GameLogicTarget::Client) == MultiplayerDriver::Framework;
#if defined(__linux__)
        const auto script = GRuntime::ScriptModuleEntryName;
        const bool visible = ::dlsym(wrapper, script) == ::dlsym(dependency, script);
#endif
        const bool inheritedScript = ReadPackagedGameLogic(wrapper) != nullptr;
        const bool inheritedDriver = ResolveMultiplayerDriver(wrapper, GameLogicTarget::Client) != MultiplayerDriver::VersionMismatch;
        dlclose(dependency);
        dlclose(wrapper);
#if defined(__linux__)
        if (!visible) {
            std::cerr << "Fixture did not expose the dependency's script entry via dlsym\n";
            return 1;
        }
#endif
        if (!own || inheritedScript || inheritedDriver) {
            std::cerr << "Direct exports found: " << own << ", inherited script: " << inheritedScript
                      << ", inherited replication: " << inheritedDriver << '\n';
            return 1;
        }
        return 0;
    }
    if (argc != 2) return 1;
    void* library = OpenLogic(argv[1]);
    if (!library) {
        std::cerr << dlerror() << '\n';
        return 1;
    }
    const bool passed = CheckPipe(library, "op\n", true) && CheckPipe(library, "op\r\n", true) &&
        CheckPipe(library, "", true) && CheckPipe(library, "ale\n", false);
    dlclose(library);
    return passed ? 0 : 1;
}

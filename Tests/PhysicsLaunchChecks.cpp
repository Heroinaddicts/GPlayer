#include "../PhysicsLaunch.h"
#include "../Replication/Admission.h"
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace GPlayer;
using Backend = GRuntime::PhysicsBackend;

void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void Parse(std::vector<const char*> args, bool valid, std::optional<Backend> expected = {}) {
    std::optional<Backend> choice;
    std::string error;
    for (int i = 0; i < static_cast<int>(args.size()); ++i) {
        Check(IsPhysicsOption(args[i]), "Option not recognized");
        if (!ParsePhysicsOption(i, static_cast<int>(args.size()), args.data(), choice, error)) {
            Check(!valid && error.find("--physics-backend") != error.npos, "Option rejected without a diagnostic");
            return;
        }
    }
    Check(valid && choice == expected, "Incorrect startup backend");
}
}

int main() {
    try {
        Parse({}, true);
        Parse({"--physics-backend", "Jolt"}, true, Backend::Jolt);
        Parse({"--physics-backend=PhysX"}, true, Backend::PhysX);
        Parse({"--physics-backend=Jolt"}, true, Backend::Jolt);
        Parse({"--physics-backend", "PhysX"}, true, Backend::PhysX);
        Parse({"--physics-backend"}, false);
        Parse({"--physics-backend="}, false);
        Parse({"--physics-backend", "--headless"}, false);
        Parse({"--physics-backend=physx"}, false);
        Parse({"--physics-backend=Jolt", "--physics-backend", "PhysX"}, false);
        Parse({"--physics-backend", "Jolt", "--physics-backend=Jolt"}, false);
        Check(!IsPhysicsOption("--physics-backends=Jolt"), "Option consumed a different key");

        using namespace GPlayer::Admission;
        const auto prefix = HelloPrefix("match", "scene", 4);
        Check(prefix == "GS.REPL.2 match scene 4 ", "Unexpected admission version");
        for (auto backend : {Backend::Jolt, Backend::PhysX}) {
            const auto hello = Hello(prefix, backend, 2);
            const auto request = ParseHello(prefix, hello, 32);
            Check(request && request->Backend == backend && request->Seat == 2, "Lost backend or seat");
            Check(!ParseHello(HelloPrefix("other", "scene", 4), hello, 32), "Wrong instance admitted");
            Check(!ParseHello(HelloPrefix("match", "scene", 5), hello, 32), "Wrong scene admitted");
        }
        for (const char* suffix : {"", "Jolt", "Jolt ", "Jolt 0", "Jolt 02", "Jolt 33",
                                   "Jolt 3 ", "Jolt 3x", "Physx 2", "PhysX 4294967296", "Other 2",
                                   "Jolt 234567890123456789"}) {
            Check(!ParseHello(prefix, prefix + suffix, 32), "Invalid physics hello accepted");
        }
        std::cout << "PASS physics launch options and admission grammar\n";
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}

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
        Check(prefix == "GS.REPL.7 match scene 4 ", "Unexpected admission version");
        constexpr Login login{UINT64_MAX, UINT64_MAX};
        for (auto backend : {Backend::Jolt, Backend::PhysX}) {
            for (auto hz : {15u, 30u, 59u, 60u, 120u}) {
                const auto request = ParseHello(prefix, Hello(prefix, backend, hz, login));
                Check(request && request->Backend == backend && request->SimulationHz == hz &&
                    request->Identity == login, "Lost simulation settings or login");
            }
            for (auto hz : {0u, 14u, 121u, UINT32_MAX})
                Check(Hello(prefix, backend, hz, login).empty(), "Encoded invalid SimulationHz");
            const auto hello = Hello(prefix, backend, 30, login);
            Check(!ParseHello(prefix, Hello("GS.REPL.6 match scene 4 ", backend, 30, login)), "Old wire admitted");
            Check(!ParseHello(HelloPrefix("other", "scene", 4), hello), "Wrong instance admitted");
            Check(!ParseHello(HelloPrefix("match", "scene", 5), hello), "Wrong scene admitted");
        }
        const auto assignment = Assign(login, 513);
        Check(!ReadSeat("GS.REPL.6 ASSIGNED " + Format(login) + " 513", login), "Old server assignment accepted");
        Check(ReadSeat(assignment, login) == 513 && !ReadSeat(assignment, {login.PlayerId, 2}) &&
              !ReadSeat(assignment, {1, login.Attempt}) && !ReadSeat(assignment + "0 ", login),
              "Stale or malformed assignment");
        Check(ReadQuery(prefix, Query(prefix, login)) == login &&
              !ParseHello(prefix, Query(prefix, login)), "Replacement query admitted a player");
        for (const char* suffix : {"", "Jolt", "Jolt ", "Jolt 30 0 1", "Jolt 30 02 1", "Jolt 30 33",
                                   "Jolt 30 3 ", "Jolt 30 3x 2", "Physx 30 2 1", "PhysX 30 0 0", "Other 30 2 1",
                                   "Jolt 30 1 0", "Jolt 30 1 01", "Jolt 30 1 1 ", "Jolt 30 1 1 1",
                                   "PhysX 30 18446744073709551616 1", "Jolt 30 1 18446744073709551616",
                                   "Jolt 1 1", "Jolt  1 1", "Jolt 14 1 1", "Jolt 121 1 1", "PhysX 030 1 1",
                                   "PhysX 30.0 1 1", "PhysX +30 1 1", "PhysX 4294967326 1 1"}) {
            Check(!ParseHello(prefix, prefix + suffix), "Invalid physics hello accepted");
        }
        std::cout << "PASS physics launch options and admission grammar\n";
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}

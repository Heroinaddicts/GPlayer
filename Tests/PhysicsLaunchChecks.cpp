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
        Check(prefix == "GS.REPL.6 match scene 4 ", "Unexpected admission version");
        constexpr Login login{UINT64_MAX, 4294967297ULL};
        for (auto backend : {Backend::Jolt, Backend::PhysX}) {
            const auto hello = Hello(prefix, backend, login);
            const auto request = ParseHello(prefix, hello);
            Check(request && request->Backend == backend && request->Identity == login, "Lost backend or login");
            Check(!ParseHello(prefix, Hello("GS.REPL.5 match scene 4 ", backend, login)), "Old wire admitted");
            Check(!ParseHello(HelloPrefix("other", "scene", 4), hello), "Wrong instance admitted");
            Check(!ParseHello(HelloPrefix("match", "scene", 5), hello), "Wrong scene admitted");
        }
        const auto assignment = Assign(login, 513);
        Check(!ReadSeat("GS.REPL.5 ASSIGNED " + Format(login) + " 513", login), "Old server assignment accepted");
        Check(ReadSeat(assignment, login) == 513 && !ReadSeat(assignment, {login.PlayerId, 2}) &&
              !ReadSeat(assignment, {1, login.Attempt}) && !ReadSeat(assignment + "0 ", login),
              "Stale or malformed assignment");
        Check(ReadQuery(prefix, Query(prefix, login)) == login &&
              !ParseHello(prefix, Query(prefix, login)), "Replacement query admitted a player");
        for (const char* suffix : {"", "Jolt", "Jolt ", "Jolt 0 1", "Jolt 02 1", "Jolt 33",
                                   "Jolt 3 ", "Jolt 3x 2", "Physx 2 1", "PhysX 0 0", "Other 2 1",
                                   "Jolt 1 0", "Jolt 1 01", "Jolt 1 1 ", "Jolt 1 1 1",
                                   "PhysX 18446744073709551616 1", "Jolt 1 18446744073709551616"}) {
            Check(!ParseHello(prefix, prefix + suffix), "Invalid physics hello accepted");
        }
        std::cout << "PASS physics launch options and admission grammar\n";
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}

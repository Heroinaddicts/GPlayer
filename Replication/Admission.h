#pragma once

#include "../PhysicsLaunch.h"
#include "../Api/ReplicationWire.h"
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>

namespace GPlayer::Admission {
inline constexpr std::string_view Mismatch = GPLAYER_REPLICATION_WIRE_TAG " PHYSICS_BACKEND_MISMATCH";
inline constexpr std::string_view RateMismatch = GPLAYER_REPLICATION_WIRE_TAG " SIMULATION_HZ_MISMATCH";
inline constexpr std::string_view Assigned = GPLAYER_REPLICATION_WIRE_TAG " ASSIGNED ";
inline constexpr std::string_view Replaced = GPLAYER_REPLICATION_WIRE_TAG " REPLACED ";
inline constexpr std::string_view Rejected = GPLAYER_REPLICATION_WIRE_TAG " LOGIN_REJECTED";

// The launcher chooses the stable identity and a fresh attempt. The server
// assigns the world-local seat. No Hosting credentials are exchanged.
struct Login {
    std::uint64_t PlayerId = 0;
    std::uint64_t Attempt = 0;
    explicit operator bool() const noexcept { return PlayerId && Attempt; }
    bool operator==(const Login&) const = default;
};

inline std::string HelloPrefix(std::string_view instance, std::string_view guid, std::uint64_t localID) {
    return GPLAYER_REPLICATION_WIRE_TAG " " + std::string(instance) + " " + std::string(guid) + " " +
           std::to_string(localID) + " ";
}

inline std::string Format(Login login) {
    return std::to_string(login.PlayerId) + " " + std::to_string(login.Attempt);
}

inline bool Number(std::string_view text, std::uint64_t& value) {
    if (text.empty() || text.front() == '0' || text.size() > 20) return false;
    std::uint64_t parsed = 0;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, parsed);
    if (result.ec != std::errc{} || result.ptr != end || !parsed) return false;
    value = parsed;
    return true;
}

inline std::optional<Login> ReadLogin(std::string_view text) {
    if (text.size() > 41) return {};
    const auto space = text.find(' ');
    Login value;
    if (space == text.npos || !Number(text.substr(0, space), value.PlayerId) ||
        !Number(text.substr(space + 1), value.Attempt)) return {};
    return value;
}

inline bool ValidSimulationHz(std::uint64_t hz) { return hz >= 15 && hz <= 120; }

inline std::string Hello(std::string prefix, GRuntime::PhysicsBackend backend, std::uint32_t simulationHz, Login login) {
    if (!login || !ValidSimulationHz(simulationHz)) return {};
    switch (backend) {
    case GRuntime::PhysicsBackend::Jolt: prefix += "Jolt "; break;
    case GRuntime::PhysicsBackend::PhysX: prefix += "PhysX "; break;
    default: return {};
    }
    return prefix + std::to_string(simulationHz) + " " + Format(login);
}

struct Request {
    GRuntime::PhysicsBackend Backend;
    std::uint32_t SimulationHz;
    Login Identity;
};

inline std::optional<Request> ParseHello(std::string_view prefix, std::string_view hello) {
    if (!hello.starts_with(prefix)) return {};
    hello.remove_prefix(prefix.size());
    if (hello.size() > 51) return {}; // "PhysX 120 " plus two decimal uint64 values.
    const auto space = hello.find(' ');
    if (space == hello.npos) return {};
    const auto backend = PhysicsBackendFromName(hello.substr(0, space));
    hello.remove_prefix(space + 1);
    const auto next = hello.find(' ');
    std::uint64_t hz = 0;
    if (!backend || next == hello.npos || !Number(hello.substr(0, next), hz) || !ValidSimulationHz(hz)) return {};
    const auto login = ReadLogin(hello.substr(next + 1));
    if (!login) return {};
    return Request{*backend, static_cast<std::uint32_t>(hz), *login};
}

inline std::string Assign(Login login, std::uint64_t seat) {
    return std::string(Assigned) + Format(login) + " " + std::to_string(seat);
}

inline std::uint64_t ReadSeat(std::string_view frame, Login login) {
    if (!frame.starts_with(Assigned)) return 0;
    frame.remove_prefix(Assigned.size());
    if (frame.size() > 62) return 0;
    const auto last = frame.rfind(' ');
    std::uint64_t seat = 0;
    return last != frame.npos && ReadLogin(frame.substr(0, last)) == login &&
           Number(frame.substr(last + 1), seat) ? seat : 0;
}

// A disconnected client can ask the original instance why its connection
// closed. This read-only operation never reserves a seat or initiates a login.
inline std::string Query(std::string prefix, Login login) {
    return prefix + "CHECK_REPLACEMENT " + Format(login);
}

inline std::optional<Login> ReadQuery(std::string_view prefix, std::string_view query) {
    if (!query.starts_with(prefix)) return {};
    query.remove_prefix(prefix.size());
    constexpr std::string_view command = "CHECK_REPLACEMENT ";
    return query.starts_with(command) ? ReadLogin(query.substr(command.size())) : std::nullopt;
}
} // namespace GPlayer::Admission

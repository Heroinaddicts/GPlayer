#pragma once

#include "../PhysicsLaunch.h"
#include <charconv>
#include <cstdint>

namespace GPlayer::Admission {
inline constexpr std::string_view Ready = "GS.REPL.2 READY";
inline constexpr std::string_view Mismatch = "GS.REPL.2 PHYSICS_BACKEND_MISMATCH";

// One reliable message identifies the world, active backend and seat. No
// Hosting credentials or transient transport handles cross this boundary.
inline std::string HelloPrefix(std::string_view instance, std::string_view guid, std::uint64_t localID) {
    return "GS.REPL.2 " + std::string(instance) + " " + std::string(guid) + " " + std::to_string(localID) + " ";
}

inline std::string Hello(std::string prefix, GRuntime::PhysicsBackend backend, std::uint32_t seat) {
    switch (backend) {
    case GRuntime::PhysicsBackend::Jolt: prefix += "Jolt "; break;
    case GRuntime::PhysicsBackend::PhysX: prefix += "PhysX "; break;
    default: return {};
    }
    return prefix + std::to_string(seat);
}

struct Request {
    GRuntime::PhysicsBackend Backend;
    std::uint32_t Seat;
};

inline std::optional<Request> ParseHello(std::string_view prefix, std::string_view hello, std::uint32_t maxSeats) {
    if (!hello.starts_with(prefix)) return {};
    hello.remove_prefix(prefix.size());
    // Bound work before searching a frame for the backend/seat separator.
    if (hello.size() > std::string_view("PhysX 4294967295").size()) return {};
    const auto space = hello.find(' ');
    if (space == hello.npos) return {};
    const auto backend = PhysicsBackendFromName(hello.substr(0, space));
    hello.remove_prefix(space + 1);
    if (!backend || hello.empty() || hello.front() == '0') return {};
    std::uint32_t seat = 0;
    const auto end = hello.data() + hello.size();
    const auto parsed = std::from_chars(hello.data(), end, seat);
    if (parsed.ec != std::errc{} || parsed.ptr != end || seat > maxSeats) return {};
    return Request{*backend, seat};
}
} // namespace GPlayer::Admission

#pragma once

#include "RuntimeProjectSettings.h"
#include <optional>
#include <string>
#include <string_view>

namespace GPlayer {
inline std::optional<GRuntime::PhysicsBackend> PhysicsBackendFromName(std::string_view name) {
    if (name == "Jolt") return GRuntime::PhysicsBackend::Jolt;
    if (name == "PhysX") return GRuntime::PhysicsBackend::PhysX;
    return {};
}

inline bool IsPhysicsOption(std::string_view argument) {
    return argument == "--physics-backend" || argument.starts_with("--physics-backend=");
}

// Called for a recognized option only. Advance past a separate value only on
// success and never include an untrusted argument in a hosted diagnostic.
inline bool ParsePhysicsOption(int& index, int argc, const char* const* argv,
                               std::optional<GRuntime::PhysicsBackend>& choice, std::string& error) {
    if (choice) {
        error = "Duplicate --physics-backend";
        return false;
    }
    const std::string_view argument(argv[index]);
    const auto equal = argument.find('=');
    const bool separate = equal == argument.npos;
    const auto value = separate ? (index + 1 < argc ? std::string_view(argv[index + 1]) : std::string_view{})
                                : argument.substr(equal + 1);
    choice = PhysicsBackendFromName(value);
    if (!choice) {
        error = "Expected Jolt or PhysX for --physics-backend";
        return false;
    }
    if (separate) ++index;
    return true;
}
} // namespace GPlayer

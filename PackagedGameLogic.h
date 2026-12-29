#pragma once
#include "Replication/GameLogicSymbol.h"
#include "RuntimeScriptApi.h"
#include <iostream>

namespace GPlayer {
// Both hosts resolve the script entry on the loaded project image. A library
// dependency must not supply a missing project export.
inline const GRuntime::ScriptModuleAPI* ReadPackagedGameLogic(void* library) {
    if (!library) return nullptr;
    const auto get = reinterpret_cast<GRuntime::fGetScriptModule>(
        GameLogicSymbol(library, GRuntime::ScriptModuleEntryName));
    const auto* api = get ? get() : nullptr;
    if (!api || api->Version != GRuntime::ScriptModuleABIVersion ||
        api->Count > 65536 || (api->Count && !api->Types) ||
        api->ModuleCount > 65536 || (api->ModuleCount && !api->Modules)) return nullptr;
    return api;
}

inline bool RegisterPackagedGameLogic(GRuntime::IGRuntime& runtime, void* library, std::string& error) {
    const auto* api = ReadPackagedGameLogic(library);
    if (!api) {
        error = "Packaged GameLogic export or SDK ABI is invalid";
        return false;
    }
    std::vector<GRuntime::ScriptTypeRegistration> types;
    if (api->Count) types.assign(api->Types, api->Types + api->Count);
    std::vector<GRuntime::GameModuleRegistration> modules;
    if (api->ModuleCount) modules.assign(api->Modules, api->Modules + api->ModuleCount);
    if (!runtime.ReplaceGameLogicTypes({}, types, modules, error)) return false;
    std::cout << "Loaded GameLogic (" << api->Count << " scripts, " << api->ModuleCount << " modules)" << std::endl;
    return true;
}
}

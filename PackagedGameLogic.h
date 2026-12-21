#pragma once
#include "RuntimeScriptApi.h"
#include <iostream>

namespace GPlayer {
inline bool RegisterPackagedGameLogic(GRuntime::IGRuntime& runtime,
    GRuntime::fGetScriptModule get, std::string& error) {
    const auto* api = get ? get() : nullptr;
    if (!api || api->Version != GRuntime::ScriptModuleABIVersion ||
        api->Count > 65536 || (api->Count && !api->Types) ||
        api->ModuleCount > 65536 || (api->ModuleCount && !api->Modules)) {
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

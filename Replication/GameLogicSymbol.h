#pragma once

#if defined(_WIN32)
#include <Windows.h>
#else
#include <dlfcn.h>
#if defined(__linux__) && !defined(__ANDROID__) && !defined(GPLAYER_HARMONYOS)
#include <link.h>
#endif
#endif

namespace GPlayer {
inline auto GameLogicSymbol(void* library, const char* name) {
#if defined(_WIN32)
    return GetProcAddress(static_cast<HMODULE>(library), name);
#elif defined(__linux__) && !defined(__ANDROID__) && !defined(GPLAYER_HARMONYOS)
    // Linux dlsym also searches dependencies. Only the project's own ELF
    // image may provide the script, host and replication entry points.
    void* symbol = ::dlsym(library, name);
    link_map* project = nullptr;
    Dl_info owner{};
    if (symbol && ::dlinfo(library, RTLD_DI_LINKMAP, &project) == 0 && project &&
        ::dladdr(symbol, &owner) && owner.dli_fbase == reinterpret_cast<void*>(project->l_addr))
        return symbol;
    return static_cast<void*>(nullptr);
#else
    return dlsym(library, name);
#endif
}
}

#pragma once

#include <dlfcn.h>

namespace GPlayer {
inline void* OpenMacGameLogic(const char* path) {
    // Only GameLogic itself may advertise script, host or replication exports.
    return ::dlopen(path, RTLD_NOW | RTLD_LOCAL | RTLD_FIRST);
}
}

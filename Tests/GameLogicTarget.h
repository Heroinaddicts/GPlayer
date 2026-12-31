#pragma once
// Reproduce the generated module exports once in each hand-built test library.
#include "../../GameSproutFramework/Api/GameSproutFramework/FrameworkApi.h"
#if defined(_WIN32)
#define MARKER_EXPORT __declspec(dllexport)
#else
#define MARKER_EXPORT __attribute__((visibility("default")))
#endif

#if !defined(TEST_NO_MARKER)
GSF_EMBED_FRAMEWORK_VERSION();
extern "C" MARKER_EXPORT unsigned GetGameSproutFrameworkVersion() noexcept {
#if defined(GAMESPROUT_INVALID_TEST_MARKER)
    return GFramework::FrameworkModuleVersion - 1u;
#else
    return GFramework::FrameworkModuleVersion;
#endif
}
#endif

#if !defined(TEST_NO_TARGET)
extern "C" MARKER_EXPORT unsigned GetGameSproutFrameworkTarget() noexcept {
#if defined(TEST_BAD_TARGET)
    return 0;
#elif defined(TEST_SERVER_TARGET)
    return 1;
#else
    return 2;
#endif
}
#endif
#if defined(TEST_SERVER_TARGET) || defined(TEST_BOTH_TARGETS)
extern "C" MARKER_EXPORT unsigned GetGameSproutServerTarget() noexcept { return 1; }
#endif
#if !defined(TEST_SERVER_TARGET) && !defined(TEST_MISSING_TARGET_NAME)
extern "C" MARKER_EXPORT unsigned GetGameSproutClientTarget() noexcept { return 2; }
#endif

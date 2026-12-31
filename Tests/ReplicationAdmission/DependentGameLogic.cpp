extern "C" unsigned GetGameSproutFrameworkVersion() noexcept;

// Force a real dylib dependency without defining either GameLogic entry point.
extern "C" __attribute__((visibility("default"))) unsigned QueryDependency() noexcept {
    return GetGameSproutFrameworkVersion();
}

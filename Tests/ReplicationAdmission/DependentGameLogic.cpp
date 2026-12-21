extern "C" unsigned GetGameSproutFrameworkReplicationVersion() noexcept;

// Force a real dylib dependency without defining either GameLogic entry point.
extern "C" __attribute__((visibility("default"))) unsigned QueryDependency() noexcept {
    return GetGameSproutFrameworkReplicationVersion();
}

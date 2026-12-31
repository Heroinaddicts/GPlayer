#pragma once

#include <Transport/StartupResources.h>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

namespace GRuntime {
class IGRuntime;
struct ResourceReference;
struct RuntimeProjectSettings;
}

namespace GPlayer {
class Package;

// Package and Runtime must outlive the loader. Configuration is applied once,
// after all initial bytes are resident and before loading the local startup scene.
class JoinResources final : public GFramework::Transport::IJoinResources {
public:
    JoinResources(Package& package, GRuntime::IGRuntime& runtime, GRuntime::RuntimeProjectSettings settings);
    ~JoinResources() override;
    bool Begin(std::span<const GRuntime::ResourceReference> roots, std::string& error) override;
    bool Poll(bool& done, std::string& error) override;
    std::uint64_t Progress() const noexcept override;
    void Cancel() noexcept override;
private:
    struct Impl;
    std::unique_ptr<Impl> _Impl;
};
}

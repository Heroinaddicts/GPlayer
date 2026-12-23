#pragma once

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

// All calls run on the owner thread. Begin copies root identities before
// returning. Poll never waits for outstanding reads. After done=true another
// Begin may request new roots. Cancellation or failure ends this session.
class IJoinResources {
public:
    virtual ~IJoinResources() = default;
    virtual bool Begin(std::span<const GRuntime::ResourceReference> roots, std::string& error) = 0;
    virtual bool Poll(bool& done, std::string& error) = 0;
    virtual std::uint64_t Progress() const noexcept = 0;
    virtual void Cancel() noexcept = 0;
};

// Package and Runtime must outlive the loader. Configuration is applied once,
// after all initial bytes are resident and before the first assembly slice.
class JoinResources final : public IJoinResources {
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

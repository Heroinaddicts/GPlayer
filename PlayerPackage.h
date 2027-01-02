#pragma once

#include "PreparedResourceProvider.h"
#include "SceneDocument.h"
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>

namespace GPlayer {
class Package final : public PreparedResources::ResourceProvider {
    using Key = PreparedResources::ResidentKey;
    struct Entry {
        eAssetType Type;
        std::uint64_t Size;
        Json::Value Descriptor;
        std::vector<Key> Dependencies;
    };
    struct Catalog {
        std::filesystem::path Directory;
        std::map<Key, Entry> Artifacts;
    };

public:
    bool Open(const std::filesystem::path& directory, std::string& error);
    bool ReadProjectSettings(GRuntime::RuntimeProjectSettings& out, std::string& error,
        std::optional<GRuntime::PhysicsBackend> backend = {}) const;
    bool LoadProjectSettings(GRuntime::IGRuntime&, std::string& error,
        std::optional<GRuntime::PhysicsBackend> backend = {}) const;
    static bool ApplyProjectSettings(GRuntime::IGRuntime&, const GRuntime::RuntimeProjectSettings&, std::string& error);

    // Each connection owns a read session. Only the worker touches Planned.
    // Its immutable catalog remains valid even when the host cancels or reopens.
    class ReadSession {
    public:
        // Owner thread between loads; a planner task never runs concurrently.
        bool Contains(const GRuntime::ResourceReference& ref) const;
        bool PrepareReadPlan(std::span<const GRuntime::ResourceReference> roots,
            PreparedResources::ReadPlan& plan, const std::function<bool()>& cancelled, std::string& error);
    private:
        friend class Package;
        std::shared_ptr<const Catalog> Source;
        std::set<Key> Planned;
    };
    // Owner thread only. Until LoadFirstScene succeeds, only the task pipeline
    // reads artifacts from disk. Cancellation revokes all access for this join.
    std::shared_ptr<ReadSession> BeginJoin();
    bool InstallResidentResources(const ReadSession&, PreparedResources::ResidentResources&&, std::string& error);
    void CancelJoin(const ReadSession&) noexcept;
    bool LoadFirstScene(GRuntime::IGRuntime&, GRuntime::IScene*&, std::string& error);
    bool ResolvePrefabPath(const std::string& path, GRuntime::ResourceReference& out,
        std::string& error) const override;
    GRuntime::ResourceReference FirstSceneReference() const {
        if (_Scenes.empty()) return {};
        return {_Scenes.front().first, _Scenes.front().second};
    }
    bool HasGameLogic() const { return _GameLogic; }
    bool Headless() const { return _Headless; }
    std::shared_ptr<const std::vector<std::uint8_t>> ConfigData() const { return _Config; }
    std::uint64_t GetRevision() const override { return _Revision; }

private:
    bool LocateArtifact(const GRuntime::ResourceReference&, eAssetType, Artifact&, std::string&) override;
    bool IsMissing(const GRuntime::ResourceReference&) override;

    std::shared_ptr<const Catalog> _Catalog = std::make_shared<Catalog>();
    std::shared_ptr<ReadSession> _Joining;
    // One immutable source per open package or join. An incremental batch
    // only adds new identities and cannot replace an existing artifact.
    std::uint64_t _Revision = 1;
    bool _ResidentOnly = false;
    PreparedResources::ResidentResources _Resident;
    std::map<std::string, GRuntime::ResourceReference> _Prefabs;
    std::vector<Key> _Scenes;
    std::shared_ptr<const std::vector<std::uint8_t>> _Config;
    bool _GameLogic = false;
    bool _Headless = false;
};
}

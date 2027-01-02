#include "PlayerPackage.h"
#include "PreparedArtifactDependencies.h"
#include "PreparedConfig.h"
#include "../GameSproutFramework/Api/GameSproutFramework/ConfigReader.hpp"
#include "RuntimeBuiltinResources.h"
#include "PreparedProjectSettings.h"
#include "ValueBinary.h"
#include <cstdlib>
#include <iostream>
#include <set>

namespace GPlayer {
namespace {
// JsonCpp's isUInt* also accepts integral floating-point values. Package
// metadata must use integer tokens, especially for exact 64-bit byte counts.
bool IsUnsignedInteger(const Json::Value& value, std::uint64_t limit) {
    return (value.type() == Json::intValue || value.type() == Json::uintValue) &&
        value.isUInt64() && value.asUInt64() <= limit;
}

std::filesystem::path PackageFilePath(std::filesystem::path path) {
#if defined(_WIN32)
    // The artifact name alone may push a short package root past MAX_PATH.
    // Normalize ordinary paths before entering the verbatim namespace. Never
    // resolve links here: the reader must inspect the original file itself.
    if (path.native().size() >= _MAX_PATH && path.is_absolute()) {
        path.make_preferred();
        const auto& name = path.native();
        if (name.starts_with(LR"(\\?\)") || name.starts_with(LR"(\\.\)")) return path;
        const auto normalized = path.lexically_normal();
        const auto& absolute = normalized.native();
        if (absolute.starts_with(LR"(\\)")) return LR"(\\?\UNC\)" + absolute.substr(2);
        if (absolute.size() >= 3 && absolute[1] == L':') return LR"(\\?\)" + absolute;
    }
#endif
    return path;
}

std::string DisplayPath(const std::filesystem::path& path) {
#if defined(_WIN32)
    const auto utf8 = path.u8string();
    return std::string(utf8.begin(), utf8.end());
#else
    return path.string();
#endif
}

bool ReadTextFile(const std::filesystem::path& path, std::string& text, std::string& error) {
    std::error_code statusError;
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(path, statusError))) {
        error = "Packaged file is missing or is not a regular file: " + DisplayPath(path);
        return false;
    }
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if (!file || size <= 0 || size > 64ull * 1024 * 1024) {
        error = "Invalid packaged file size: " + DisplayPath(path);
        return false;
    }
    text.resize(static_cast<std::size_t>(size));
    if (file.seekg(0) && file.read(text.data(), static_cast<std::streamsize>(text.size()))) return true;
    error = "Cannot read packaged file: " + DisplayPath(path);
    return false;
}

bool ReadConfig(const std::filesystem::path& directory, const Json::Value& record,
                std::shared_ptr<const std::vector<std::uint8_t>>& data, std::string& error) {
    namespace fs = std::filesystem;
    using namespace GFramework::ConfigDetail;
    const auto path = PackageFilePath(directory / "Config" / "Config.bin");
    if (!PreparedResources::ValidConfigRecord(record) || record["Size"].asUInt64() < HeaderSize ||
        record["Size"].asUInt64() > MaxFileBytes) {
        error = "Invalid Player.json Config metadata for " + DisplayPath(path);
        return false;
    }
    std::error_code ec;
    if (!fs::is_directory(fs::symlink_status(path.parent_path(), ec)) ||
        !fs::is_regular_file(fs::symlink_status(path, ec))) {
        error = "Missing or invalid packaged file: " + DisplayPath(path);
        return false;
    }
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto size = static_cast<std::streamsize>(record["Size"].asUInt64());
    if (!input || input.tellg() != size || !input.seekg(0)) {
        error = "Cannot open packaged file or incorrect size: " + DisplayPath(path);
        return false;
    }
    auto bytes = std::make_shared<std::vector<std::uint8_t>>(static_cast<std::size_t>(size));
    if (!input.read(reinterpret_cast<char*>(bytes->data()), size) ||
        PreparedResources::ConfigChecksum(*bytes) != record["Fnv64"].asUInt64()) {
        error = "Unreadable or damaged packaged file: " + DisplayPath(path);
        return false;
    }
    if (!CheckEnvelope(*bytes, error)) return false;
    data = std::move(bytes);
    return true;
}
}

bool Package::Open(const std::filesystem::path& directory, std::string& error) {
    std::string text;
    if (!ReadTextFile(PackageFilePath(directory / "Player.json"), text, error)) return false;
    Json::Value manifest;
    if (!ProjectSettingsFormat::Parse(text, manifest, error)) return false;
    if (!manifest.isObject() || manifest["Version"] != 1 || !manifest["Scenes"].isArray() ||
        manifest["Scenes"].empty() || !manifest["Artifacts"].isArray() || !manifest["GameLogic"].isBool()) {
        error = "Invalid Player.json manifest";
        return false;
    }
    if (!manifest["Headless"].isBool()) {
        error = "Player.json requires a boolean Headless field";
        return false;
    }
    auto catalog = std::make_shared<Catalog>();
    catalog->Directory = directory;
    auto& artifacts = catalog->Artifacts;
    const bool headless = manifest["Headless"].asBool();
    if (!PreparedResources::ValidateArtifactDependencies(manifest["Artifacts"], headless, error)) return false;
    std::map<std::string, GRuntime::ResourceReference> prefabs;
    for (const auto& entry : manifest["Artifacts"]) {
        Key key;
        if (!PreparedResources::ArtifactKey(entry, key)) {
            error = "Invalid Player artifact identity";
            return false;
        }
        const auto invalid = [&](const char* field) {
            error = "Invalid Player artifact " + std::string(field) + ": " +
                PreparedResources::ArtifactFilename(key.first, key.second);
            return false;
        };
        if (!IsUnsignedInteger(entry["Type"], UINT16_MAX)) return invalid("Type");
        if (!IsUnsignedInteger(entry["DataVersion"], UINT32_MAX)) return invalid("DataVersion");
        if (!IsUnsignedInteger(entry["Size"], UINT64_MAX)) return invalid("Size");
        if (!entry["Descriptor"].isObject()) return invalid("Descriptor");
        const auto type = static_cast<eAssetType>(entry["Type"].asUInt());
        if (type == eAssetType::Unknown) return invalid("Type");
        const auto version = PreparedResources::CurrentDataVersion(type);
        if (entry["DataVersion"].asUInt() != version) {
            error = "Unsupported Player artifact DataVersion " + std::to_string(entry["DataVersion"].asUInt()) +
                " (expected " + std::to_string(version) + "): " + PreparedResources::ArtifactFilename(key.first, key.second);
            return false;
        }
        Entry artifact{type, entry["Size"].asUInt64(), entry["Descriptor"], {}};
        if (!headless) {
            const auto& edges = entry["Dependencies"];
            artifact.Dependencies.reserve(edges.size());
            for (const auto& edge : edges)
                PreparedResources::ArtifactKey(edge, artifact.Dependencies.emplace_back());
        }
        artifacts.emplace(key, std::move(artifact));
        if (type == eAssetType::Prefab) {
            const auto& path = entry["SourcePath"];
            if (!path.isString() || !GRuntime::IsValidPrefabPath(path.asString())) {
                error = "Missing or invalid Player.json Prefab SourcePath: " +
                    PreparedResources::ArtifactFilename(key.first, key.second);
                return false;
            }
            if (!prefabs.emplace(path.asString(), GRuntime::ResourceReference{key.first, key.second}).second) {
                error = "Duplicate Player.json Prefab SourcePath: " + path.asString();
                return false;
            }
        }
    }
    std::vector<Key> scenes;
    std::set<Key> uniqueScenes;
    for (const auto& entry : manifest["Scenes"]) {
        Key key;
        if (!PreparedResources::ArtifactKey(entry, key) || !uniqueScenes.insert(key).second) {
            error = "Invalid or duplicate Player scene";
            return false;
        }
        const auto artifact = artifacts.find(key);
        if (artifact == artifacts.end() || artifact->second.Type != eAssetType::Scene) {
            error = "Enabled scene is missing from the Player artifacts";
            return false;
        }
        scenes.push_back(std::move(key));
    }
    std::shared_ptr<const std::vector<std::uint8_t>> config;
    if (manifest.isMember("Config") && !ReadConfig(directory, manifest["Config"], config, error)) return false;
    _Config = std::move(config);
    _Joining.reset();
    _ResidentOnly = false;
    _Resident.clear();
    _Catalog = std::move(catalog);
    _Prefabs = std::move(prefabs);
    _Scenes = std::move(scenes);
    _GameLogic = manifest["GameLogic"].asBool();
    _Headless = headless;
    ++_Revision;
    return true;
}

bool Package::ResolvePrefabPath(const std::string& path, GRuntime::ResourceReference& out, std::string& error) const {
    out = {};
    if (!GRuntime::IsValidPrefabPath(path)) {
        error = "Invalid Assets-relative Prefab path: " + path;
        return false;
    }
    const auto found = _Prefabs.find(path);
    if (found == _Prefabs.end()) {
        error = "Prefab is missing from Player.json: " + path;
        return false;
    }
    out = found->second;
    error.clear();
    return true;
}

std::shared_ptr<Package::ReadSession> Package::BeginJoin() {
    auto session = std::make_shared<ReadSession>();
    session->Source = _Catalog;
    _Joining = session;
    _Resident.clear();
    _ResidentOnly = true;
    ++_Revision;
    return session;
}

bool Package::ReadSession::Contains(const GRuntime::ResourceReference& ref) const {
    // Builtin meshes never enter Planned. Recognize the same valid primitives
    // as PrepareReadPlan before the host queues a task.
    return GRuntime::GetBuiltinMeshName(ref) ||
        Planned.contains({PreparedResources::CanonicalGuid(ref.Guid), ref.LocalID});
}

bool Package::ReadSession::PrepareReadPlan(std::span<const GRuntime::ResourceReference> roots,
        PreparedResources::ReadPlan& plan, const std::function<bool()>& cancelled, std::string& error) {
    plan.Entries.clear();
    if (!Source) { error = "No catalog for prepared read"; return false; }
    std::vector<const Key*> queue;
    const auto schedule = [&](const Key& key) {
        if (auto [it, added] = Planned.insert(key); added) queue.push_back(&*it);
    };
    for (const auto& root : roots) {
        if (cancelled && cancelled()) { error = "Cancelled local resource plan"; return false; }
        if (GRuntime::GetBuiltinMeshName(root)) continue;
        schedule({PreparedResources::CanonicalGuid(root.Guid), root.LocalID});
    }
    // Planned keys live in a set, so queue pointers survive insertions.
    // An invalid plan permanently fails the join; retries start a fresh session.
    for (std::size_t i = 0; i < queue.size(); ++i) {
        if (cancelled && cancelled()) { error = "Cancelled local resource plan"; return false; }
        const auto& key = *queue[i];
        const auto found = Source->Artifacts.find(key);
        const auto filename = PreparedResources::ArtifactFilename(key.first, key.second);
        if (found == Source->Artifacts.end()) {
            error = "Missing or invalid local resource in Player.json: " + filename;
            return false;
        }
        const auto& entry = found->second;
        plan.Entries.push_back({{key.first, key.second}, entry.Type, PreparedResources::CurrentDataVersion(entry.Type),
            entry.Size, PackageFilePath(Source->Directory / "Artifact" / filename), entry.Descriptor});
        for (const auto& edge : entry.Dependencies) schedule(edge);
    }
    return true;
}

bool Package::InstallResidentResources(const ReadSession& session, PreparedResources::ResidentResources&& batch,
                                       std::string& error) {
    if (_Joining.get() != &session || session.Source != _Catalog ||
        _Resident.size() + batch.size() != session.Planned.size()) {
        error = "Stale or incomplete local resource batch";
        return false;
    }
    for (const auto& [key, data] : batch) {
        const auto found = _Catalog->Artifacts.find(key);
        if (found == _Catalog->Artifacts.end() || !session.Planned.contains(key) || _Resident.contains(key) ||
            data.Type != found->second.Type || data.DataVersion != PreparedResources::CurrentDataVersion(data.Type) ||
            !data.Bytes || data.Bytes->size() != found->second.Size || data.Descriptor != found->second.Descriptor) {
            error = "Invalid local resource batch entry: " + PreparedResources::ArtifactFilename(key.first, key.second);
            return false;
        }
    }
    _Resident.merge(batch);
    return true;
}

void Package::CancelJoin(const ReadSession& session) noexcept {
    if (_Joining.get() != &session) return;
    _Joining.reset();
    _ResidentOnly = true;
    _Resident.clear();
    ++_Revision;
}

bool Package::LocateArtifact(const GRuntime::ResourceReference& reference, eAssetType type,
    Artifact& artifact, std::string& error) {
    const Key key{PreparedResources::CanonicalGuid(reference.Guid), reference.LocalID};
    if (const auto found = _Resident.find(key); _ResidentOnly || found != _Resident.end()) {
        if (found == _Resident.end() || found->second.Type != type) {
            error = "Packaged resource not resident or wrong type: " + PreparedResources::ArtifactFilename(key.first, key.second);
            return false;
        }
        const auto& data = found->second;
        artifact = {{}, data.Bytes->size(), data.Descriptor, data.Bytes};
        return true;
    }
    const auto found = _Catalog->Artifacts.find(key);
    if (found == _Catalog->Artifacts.end() || found->second.Type != type) {
        error = "Packaged resource is missing or has the wrong type: " + reference.Guid + "_" + std::to_string(reference.LocalID);
        return false;
    }
    const auto path = PackageFilePath(_Catalog->Directory / "Artifact" /
        PreparedResources::ArtifactFilename(found->first.first, found->first.second));
    std::error_code statusError;
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(path, statusError))) {
        error = "Packaged artifact is missing or is not a regular file: " + DisplayPath(path);
        return false;
    }
    artifact = {path, found->second.Size, found->second.Descriptor};
    return true;
}

bool Package::IsMissing(const GRuntime::ResourceReference& reference) {
    if (GRuntime::IsBuiltinResource(reference)) return !GRuntime::GetBuiltinMeshName(reference);
    return PreparedResources::ValidGuid(reference.Guid) && reference.LocalID &&
        !_Catalog->Artifacts.contains({PreparedResources::CanonicalGuid(reference.Guid), reference.LocalID});
}

bool Package::ReadProjectSettings(GRuntime::RuntimeProjectSettings& out, std::string& error,
                                  std::optional<GRuntime::PhysicsBackend> backend) const {
    const auto path = PackageFilePath(_Catalog->Directory / "ProjectSettings.json");
    std::string text;
    GRuntime::RuntimeProjectSettings settings;
    // Always validate the packaged document first. An override only affects
    // this Runtime and must never hide invalid data or rewrite the package.
    if (!ReadTextFile(path, text, error) || !ProjectSettingsFormat::Decode(text, settings, error)) return false;
    if (backend) settings.PhysicsBackend = *backend;
    out = std::move(settings);
    return true;
}

bool Package::LoadProjectSettings(GRuntime::IGRuntime& runtime, std::string& error,
                                  std::optional<GRuntime::PhysicsBackend> backend) const {
    GRuntime::RuntimeProjectSettings settings;
    return ReadProjectSettings(settings, error, backend) && ApplyProjectSettings(runtime, settings, error);
}

bool Package::ApplyProjectSettings(GRuntime::IGRuntime& runtime, const GRuntime::RuntimeProjectSettings& settings,
                                   std::string& error) {
    const auto selected = ProjectSettingsFormat::PhysicsBackendName(settings.PhysicsBackend);
    if (!runtime.SetProjectSettings(settings, error) ||
        runtime.GetProjectSettings().PhysicsBackend != settings.PhysicsBackend) {
        // The hosted server may only log validated names, not the Runtime's
        // free-form diagnostic or the contents of the project document.
        std::cerr << "Game/ProjectSettings.json: cannot apply PhysicsBackend=" << selected << '\n';
        if (error.empty()) error = "Runtime did not apply the requested physics backend";
        return false;
    }
    if (runtime.GetProjectSettings().SimulationHz != settings.SimulationHz) {
        error = "Game/ProjectSettings.json: Runtime did not apply SimulationHz";
        return false;
    }
    std::cout << "PhysicsBackend=" << selected << '\n'
              << "SimulationHz=" << settings.SimulationHz << std::endl;
    return true;
}

bool Package::LoadFirstScene(GRuntime::IGRuntime& runtime,
    GRuntime::IScene*& scene, std::string& error) {
    if (_Scenes.empty()) {
        error = "Player has no enabled scene";
        return false;
    }
    const auto& [guid, localID] = _Scenes.front();
    Json::Value descriptor;
    std::vector<std::uint8_t> bytes;
    if (!Read({guid, localID}, eAssetType::Scene, descriptor, bytes, error)) return false;
    Json::Value envelope;
    if (descriptor["Format"] != "GameSproutDocument" || descriptor["Encoding"] != "BinaryValueLE1" ||
        !ObjectDocumentBinary::Decode(bytes, envelope) || envelope["Format"] != "GameSproutDocument" ||
        !envelope["Data"].isObject()) {
        error = "Invalid prepared startup scene: " + PreparedResources::ArtifactFilename(guid, localID);
        return false;
    }
    SceneDocument::PreparedScene prepared;
    SceneDocument::ObjectIDs identities;
    if (!SceneDocument::Prepare(std::move(envelope["Data"]), prepared, error) ||
        !SceneDocument::Instantiate(prepared, runtime, scene, identities, error)) return false;
    // Gameplay can now request local prefabs outside the startup dependency
    // closure. Resident identities still use their original immutable bytes.
    _ResidentOnly = false;
    return true;
}
}

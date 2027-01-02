#include "PlayerPackage.h"
#include "GRuntimeExport.h"
#include "PreparedProjectSettings.h"
#include "PreparedConfig.h"
#include "../../GameSproutFramework/Api/GameSproutFramework/ConfigData.hpp"
#include "../../GameSproutFramework/Api/GameSproutFramework/ConfigReader.hpp"
#include "PlayerFixture.h"
#include <array>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <random>
#include <stdexcept>
#include <utility>

namespace {
namespace fs = std::filesystem;
using Mode = GRuntime::AntiAliasingMode;
using Backend = GRuntime::PhysicsBackend;
constexpr auto DefaultBackend = GRuntime::DefaultPhysicsBackend;

void Check(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

struct TemporaryPackage {
    fs::path Directory = fs::temp_directory_path() / ("gs-player-" + std::to_string(std::random_device{}()));
    TemporaryPackage() { Check(fs::create_directory(Directory), "Cannot create temporary package"); }
    ~TemporaryPackage() { std::error_code ignored; fs::remove_all(Directory, ignored); }
};

using PlayerFixture::Write;
using PlayerFixture::WriteStartupScene;

void CheckConfigData(const fs::path& directory) {
    using namespace GFramework;
    GPlayer::Package package;
    std::string error;
    Check(package.Open(directory, error) && !package.ConfigData(), "Empty project published config data");
    std::unique_ptr<GRuntime::IGRuntime> first(Export(RUNTIME_LIBRARY_DIRECTORY));
    std::unique_ptr<GRuntime::IGRuntime> second(Export(RUNTIME_LIBRARY_DIRECTORY));
    Check(first && second, "Cannot load the Runtime SDK");
    ConfigDataBinding binding, other;
    Check(binding.Publish(first.get(), {}, error) && !AcquireConfigData(first.get()), "Expected no service");
    const auto path = directory / "Player.json";
    const auto file = directory / "Config" / "Config.bin";
    fs::create_directory(file.parent_path());
    Json::Value manifest;
    std::ifstream(path) >> manifest;
    std::vector<std::uint8_t> bytes(ConfigDetail::HeaderSize + 1);
    std::copy(ConfigDetail::Magic.begin(), ConfigDetail::Magic.end(), bytes.begin());
    bytes[ConfigDetail::HeaderSize - 4] = 1;
    const auto writeConfig = [&] {
        Write(file, {reinterpret_cast<const char*>(bytes.data()), bytes.size()});
    };
    const auto writeManifest = [&] {
        manifest["Config"] = PreparedResources::ConfigRecord(bytes);
        Write(path, PreparedResources::JsonText(manifest));
    };
    writeManifest();
    Check(!package.Open(directory, error) && error.find("Config.bin") != std::string::npos, "Accepted missing data");
    writeConfig();
    Check(package.Open(directory, error) && package.ConfigData() && *package.ConfigData() == bytes, error);
    Check(binding.Publish(first.get(), package.ConfigData(), error), error);
    const auto pinned = AcquireConfigData(first.get());
    Check(pinned == package.ConfigData() && !AcquireConfigData(second.get()), "Snapshot leaked across worlds");
    Check(!other.Publish(first.get(), pinned, error), "Service name collision overwrote a binding");
    Check(other.Publish(second.get(), pinned, error), error);

    bytes.back() = 9;
    writeConfig();
    Check(!package.Open(directory, error) && package.ConfigData() == pinned, "Accepted a same-size replacement");
    writeManifest();
    Check(package.Open(directory, error) && binding.Publish(first.get(), package.ConfigData(), error), error);
    Check(AcquireConfigData(first.get()) == package.ConfigData() && *package.ConfigData() == bytes &&
          AcquireConfigData(second.get()) == pinned && pinned->back() == 0, "Publication mutated an older snapshot");
    bytes.front() = 0;
    writeConfig();
    writeManifest();
    Check(!package.Open(directory, error), "Accepted bad config magic");
    manifest["Config"]["Size"] = Json::UInt64(ConfigDetail::MaxFileBytes + 1);
    Write(path, PreparedResources::JsonText(manifest));
    Check(!package.Open(directory, error), "Accepted oversized data");
    manifest["Config"] = Json::Value();
    Write(path, PreparedResources::JsonText(manifest));
    Check(!package.Open(directory, error), "Accepted a null config record");
    WriteStartupScene(directory, true);
    Check(package.Open(directory, error) && !package.ConfigData(), "Retained stale package data");
    Check(binding.Publish(first.get(), {}, error) && !AcquireConfigData(first.get()), "Did not remove config data");
    other.Reset();
    Check(!AcquireConfigData(second.get()) && !AcquireConfigData(nullptr), "Unregister retained a stale binding");
}

#if defined(_WIN32)
int CheckPackagePaths(TemporaryPackage& fixture, bool link) {
    const auto root = fixture.Directory;
    // Stage and clean up the whole tree through an extended path, independently
    // of the unprefixed absolute path handed to the package reader.
    const auto& name = root.native();
    if (!name.starts_with(LR"(\\?\)"))
        fixture.Directory = name.starts_with(LR"(\\)") ? LR"(\\?\UNC\)" + name.substr(2) : LR"(\\?\)" + name;
    const auto file = fs::directory_iterator(fixture.Directory / "Artifact")->path().filename();
    const auto relative = fs::path("Artifact") / file;
    GRuntime::RuntimeProjectSettings settings;
    settings.Tags.push_back({1, "Player"});
    settings.NextTagID = 2;
    GPlayer::Package package;
    std::unique_ptr<GRuntime::IGRuntime> runtime(Export(RUNTIME_LIBRARY_DIRECTORY));
    Check(runtime != nullptr, "Cannot load the matching Runtime SDK");
    runtime->SetResourceProvider(&package);
    std::string error;
    for (const unsigned length : {259, 260, 265, 271, 286, 350}) {
        if (link && length != 350) continue;
        auto suffix = fs::path(L"场景") / std::to_wstring(length);
        auto size = (root / suffix / relative).native().size();
        while (size + 1 < length) {
            const auto extra = length - size > 128 ? 64 : length - size - 1;
            suffix /= std::wstring(extra, L'x');
            size += extra + 1;
        }
        const auto directory = root / suffix;
        const auto staging = fixture.Directory / suffix;
        Check(fs::create_directories(staging), "Cannot create long package path");
        WriteStartupScene(staging, true);
        Write(staging / "ProjectSettings.json", PreparedResources::JsonText(ProjectSettingsFormat::EncodeDocument(settings)));
        std::cout << "Artifact path length " << (directory / relative).native().size() << '\n';
        Check(package.Open(directory, error) && package.LoadProjectSettings(*runtime, error), error);
        GRuntime::IScene* scene = nullptr;
        Check(package.LoadFirstScene(*runtime, scene, error) && scene && scene->GetMainCamera(), error);
        const auto session = package.BeginJoin();
        PreparedResources::ReadPlan plan;
        PreparedResources::ResidentResources batch;
        Check(session->PrepareReadPlan(std::array{package.FirstSceneReference()}, plan, {}, error) &&
            PreparedResources::ReadPrepared(plan, batch, {}, {}, error) && batch.size() == 1, error);
        Check(package.Open(staging, error), error);
        Check(package.Open(directory.generic_wstring() + L"/./Artifact/..", error), error);
        Check(package.ReadProjectSettings(settings, error), error);
        const auto artifact = staging / relative;
        const auto target = staging / "original.gsasset";
        fs::rename(artifact, target);
        if (link) {
            std::error_code ec;
            fs::create_symlink(target, artifact, ec);
            if (ec.value() == 1314) { // ERROR_PRIVILEGE_NOT_HELD
                std::cout << "Creating a symbolic link requires developer mode or a symlink privilege\n";
                return 77;
            }
            Check(!ec && fs::is_regular_file(artifact) && fs::is_symlink(artifact), "Cannot create test file link");
        }
        Check(package.Open(directory, error), error);
        Check(!package.LoadFirstScene(*runtime, scene, error) &&
            error.find("not a regular file") != error.npos && error.find(file.string()) != error.npos,
            "Missing or linked scene must report its artifact");
        Check(!PreparedResources::ReadPrepared(plan, batch, {}, {}, error) && batch.empty(),
            "Join accepted a missing or linked artifact");
    }
    return 0;
}
#endif

void CheckArtifactVersions(const fs::path& directory) {
    const auto path = directory / "Player.json";
    Json::Value manifest;
    std::ifstream(path) >> manifest;
    auto& item = manifest["Artifacts"][1];
    constexpr auto guid = "1234567890abcdef1234567890abcdef";
    item["Guid"] = guid;
    item["LocalID"] = 2u;
    item["Size"] = 8u;
    item["Descriptor"] = Json::Value(Json::objectValue);
    item["Dependencies"] = Json::Value(Json::arrayValue);
    GPlayer::Package package;
    std::string error;
    for (auto type : {eAssetType::Mesh, eAssetType::AnimationClip, eAssetType::AvatarMask, eAssetType::Shader,
                      eAssetType::Model}) {
        const auto version = PreparedResources::CurrentDataVersion(type);
        item["Type"] = static_cast<unsigned>(type);
        item["DataVersion"] = version;
        Write(path, PreparedResources::JsonText(manifest));
        Check(package.Open(directory, error), error);
        const auto revision = package.GetRevision();
        const auto reject = [&](const char* field, Json::Value invalid) {
            const auto original = item[field];
            item[field] = std::move(invalid);
            Write(path, PreparedResources::JsonText(manifest));
            item[field] = original;
            error.clear();
            Check(!package.Open(directory, error) && package.GetRevision() == revision && error.find(field) != error.npos &&
                error.find(PreparedResources::ArtifactFilename(guid, 2)) != error.npos,
                std::string("Wrong artifact accepted or missing identity for ") + field + ": " + error);
        };
        reject("DataVersion", version + 1);
        reject("DataVersion", double(version));
        reject("Type", double(static_cast<unsigned>(type)));
        reject("Size", 8.0);
        reject("Descriptor", Json::Value(Json::arrayValue));
    }
}

void CheckSimulationRate(GPlayer::Package& package, const fs::path& path) {
    GRuntime::RuntimeProjectSettings settings, loaded;
    Check(settings.SimulationHz == 60, "Unexpected default simulation rate");
    std::string error;
    for (auto hz : {15u, 30u, 59u, 60u, 120u}) {
        settings.SimulationHz = hz;
        const auto document = ProjectSettingsFormat::EncodeDocument(settings);
        Check(document["Version"].asUInt() == 4 && document["SimulationHz"].asUInt() == hz,
            "Package omitted the simulation rate");
        Write(path, PreparedResources::JsonText(document));
        Check(package.ReadProjectSettings(loaded, error, DefaultBackend) && loaded == settings, error);
    }
    auto document = ProjectSettingsFormat::EncodeDocument(settings);
    const auto reject = [&](const char* field) {
        Write(path, PreparedResources::JsonText(document));
        Check(!package.ReadProjectSettings(loaded, error, DefaultBackend) && loaded == settings &&
            error.find("ProjectSettings.json") != error.npos && error.find(field) != error.npos,
            std::string("Bad package not rejected atomically: ") + field + " " + error);
    };
    document.removeMember("SimulationHz");
    reject("SimulationHz");
    for (const auto& invalid : {Json::Value(14), Json::Value(121), Json::Value(-1), Json::Value("30"),
                                Json::Value(30.0), Json::Value(30.5), Json::Value(false), Json::Value()}) {
        document["SimulationHz"] = invalid;
        reject("SimulationHz");
    }
    document["SimulationHz"] = 30;
    document["Version"] = 3;
    reject("Version");
}

void CheckPrefabIndex(const fs::path& directory) {
    const auto path = directory / "Player.json";
    Json::Value manifest;
    std::ifstream(path) >> manifest;
    auto prefab = manifest["Artifacts"][0];
    prefab["Guid"] = "B00112233445566778899AABBCCDDEEF";
    prefab["LocalID"] = 42;
    prefab["Type"] = static_cast<unsigned>(eAssetType::Prefab);
    prefab["DataVersion"] = PreparedResources::CurrentDataVersion(eAssetType::Prefab);
    auto& item = manifest["Artifacts"].append(prefab);
    GPlayer::Package package;
    std::string error;
    const auto open = [&] {
        Write(path, PreparedResources::JsonText(manifest));
        error.clear();
        return package.Open(directory, error);
    };
    item.removeMember("Dependencies");
    Check(!open() && error.find("Dependencies") != std::string::npos, "Accepted absent dependency table");
    item["Dependencies"] = Json::Value(Json::arrayValue);
    Check(!open() && error.find("SourcePath") != std::string::npos, "Accepted a Prefab without SourcePath");
    item["SourcePath"] = 1;
    Check(!open() && error.find("SourcePath") != std::string::npos, "Accepted a numeric Prefab path");
    for (const char* invalid : {"", "C:/Character.prefab", "/Character.prefab", "../a.prefab",
                                "Prefabs/../a.prefab", "Prefabs//a.prefab", "Prefabs\\a.prefab", "a.scene"}) {
        item["SourcePath"] = invalid;
        Check(!open() && error.find("SourcePath") != std::string::npos, "Accepted invalid Prefab path");
    }
    constexpr auto source = "Prefabs/角色.prefab";
    item["SourcePath"] = source;
    Check(open(), error);
    auto& edges = manifest["Artifacts"][0]["Dependencies"];
    Json::Value target;
    target["Guid"] = "b00112233445566778899aabbccddeef";
    target["LocalID"] = 43;
    edges.append(target);
    Check(!open() && error.find("43") != std::string::npos, "Accepted unresolved dependency");
    edges[0]["LocalID"] = 42;
    Check(open(), error);
    target["Guid"] = item["Guid"];
    target["LocalID"] = 42;
    edges.append(target);
    Check(!open() && error.find("duplicate") != std::string::npos, "Accepted duplicate dependency");
    edges.clear();
    target["Path"] = "invalid";
    edges.append(target);
    Check(!open() && !error.empty(), "Accepted dependency with a source path");
    edges.clear();
    Check(open(), error);
    // No corresponding Prefab file exists. Resolve must use the in-memory manifest index.
    GRuntime::ResourceReference reference;
    Check(package.ResolvePrefabPath(source, reference, error) &&
        reference.Guid == "b00112233445566778899aabbccddeef" && reference.LocalID == 42, "Wrong Prefab identity");
    GRuntime::PrefabData data{{1}};
    Check(!package.LoadPrefab(reference, data, error) && data.Bytes.empty() &&
        error.find(PreparedResources::ArtifactFilename(reference.Guid, reference.LocalID)) != std::string::npos,
        "Missing local Prefab did not report the failed artifact");
    for (const char* invalid : {"prefabs/角色.prefab", "../角色.prefab", "Missing.prefab"}) {
        error.clear();
        reference = {"stale", 42};
        Check(!package.ResolvePrefabPath(invalid, reference, error) && reference.Guid.empty() &&
            !reference.LocalID && !error.empty(), "Failed lookup retained an old Prefab reference");
    }
    auto duplicate = item;
    duplicate["Guid"] = "c00112233445566778899aabbccddeef";
    manifest["Artifacts"].append(duplicate);
    Check(!open() && error.find(source) != std::string::npos, "Accepted ambiguous Prefab path");
    manifest["Artifacts"][2]["SourcePath"] = "prefabs/角色.prefab";
    Check(open() && package.ResolvePrefabPath("prefabs/角色.prefab", reference, error) &&
        reference.Guid == "c00112233445566778899aabbccddeef", "Prefab path matching ignored case");
    WriteStartupScene(directory);
    Check(package.Open(directory, error) && !package.ResolvePrefabPath(source, reference, error),
        "Reopened package retained an obsolete Prefab path");
    WriteStartupScene(directory, true);
    Check(package.Open(directory, error) && package.Headless(), "Server requires a client dependency table");
}
}

int main(int argc, char** argv) {
    try {
        TemporaryPackage fixture;
        WriteStartupScene(fixture.Directory);
#if defined(_WIN32)
        if (argc == 2 && std::string_view(argv[1]) == "--package-paths") return CheckPackagePaths(fixture, false);
        if (argc == 2 && std::string_view(argv[1]) == "--package-symlink") return CheckPackagePaths(fixture, true);
#endif
        if (argc == 2 && std::string_view(argv[1]) == "--prefab-paths") {
            CheckPrefabIndex(fixture.Directory);
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--artifact-versions") {
            CheckArtifactVersions(fixture.Directory);
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--config-data") {
            CheckConfigData(fixture.Directory);
            return 0;
        }
        GPlayer::Package package;
        std::string error;
        Check(package.Open(fixture.Directory, error), error);
        if (argc == 2 && std::string_view(argv[1]) == "--simulation-rate") {
            CheckSimulationRate(package, fixture.Directory / "ProjectSettings.json");
            return 0;
        }
        std::unique_ptr<GRuntime::IGRuntime> runtime(Export(RUNTIME_LIBRARY_DIRECTORY));
        Check(runtime != nullptr, "Cannot load the matching Runtime SDK");
        runtime->SetResourceProvider(&package);
        Check(runtime->GetProjectSettings().AntiAliasing == Mode::Off, "Runtime default must be Off");
        Check(runtime->GetProjectSettings().PhysicsBackend == DefaultBackend, "Runtime platform default mismatch");
        Check(runtime->GetProjectSettings().SimulationHz == 60, "Unexpected Runtime simulation rate");
        const auto defaultName = ProjectSettingsFormat::PhysicsBackendName(DefaultBackend);
        const auto path = fixture.Directory / "ProjectSettings.json";
        GRuntime::RuntimeProjectSettings settings;
        settings.SimulationHz = 30;
        settings.Tags.push_back({1, "Player"});
        settings.NextTagID = 2;
        for (const auto& [mode, name] : {std::pair{Mode::SSAA2x, "SSAA2x"},
                 std::pair{Mode::Off, "Off"}, std::pair{Mode::SSAA4x, "SSAA4x"}}) {
            settings.AntiAliasing = mode;
            const auto encoded = ProjectSettingsFormat::EncodeDocument(settings);
            Check(encoded["Version"].asUInt() == 4 && encoded["SimulationHz"].asUInt() == 30 &&
                encoded["AntiAliasing"] == name &&
                encoded["PhysicsBackend"] == defaultName, "Unexpected packaged settings format");
            Write(path, PreparedResources::JsonText(encoded));
            Check(package.LoadProjectSettings(*runtime, error), error);
            Check(runtime->GetProjectSettings() == settings, "Packaged settings differ from Runtime settings");
            std::cout << "Loaded " << name << '\n';
        }

        auto document = ProjectSettingsFormat::EncodeDocument(settings);
        document["PhysicsBackend"] = DefaultBackend == Backend::Jolt ? "PhysX" : "Jolt";
        const auto original = PreparedResources::JsonText(document);
        Write(path, original);
        Check(package.LoadProjectSettings(*runtime, error, DefaultBackend), error);
        Check(runtime->GetProjectSettings() == settings, "Override must select only the requested backend");
        {
            std::ifstream file(path, std::ios::binary);
            Check(std::string(std::istreambuf_iterator<char>(file), {}) == original,
                "A launch override changed the packaged document");
        }

        GRuntime::IScene* scene = nullptr;
        Check(package.LoadFirstScene(*runtime, scene, error), error);
        Check(scene && scene->GetMainCamera() && scene->GetMainCamera()->GetGameObject()->GetTagID() == 1,
            "Startup scene did not receive the project tag");

        const auto reject = [&](const char* field) {
            error.clear();
            Check(!package.LoadProjectSettings(*runtime, error), std::string("Accepted invalid ") + field);
            Check(error.find("ProjectSettings.json") != std::string::npos && error.find(field) != std::string::npos,
                "Missing packaged settings diagnostic for " + std::string(field) + ": " + error);
            Check(runtime->GetProjectSettings() == settings, "Failed load changed Runtime settings");
        };
        const auto rejectBackend = [&] {
            Write(path, PreparedResources::JsonText(document));
            reject("PhysicsBackend");
            error.clear();
            Check(!package.LoadProjectSettings(*runtime, error, DefaultBackend) &&
                error.find("PhysicsBackend") != std::string::npos, "Override hid an invalid backend");
            Check(runtime->GetProjectSettings() == settings, "Failed override changed Runtime settings");
        };
        document.removeMember("PhysicsBackend");
        rejectBackend();
        for (const auto& invalid : {Json::Value("physx"), Json::Value(""), Json::Value(1), Json::Value()}) {
            document["PhysicsBackend"] = invalid;
            rejectBackend();
        }
        document["PhysicsBackend"] = defaultName;
        document.removeMember("AntiAliasing");
        Write(path, PreparedResources::JsonText(document));
        reject("AntiAliasing");
        for (const auto& invalid : {Json::Value("SSAA8x"), Json::Value("ssaa2x"), Json::Value(2), Json::Value()}) {
            document["AntiAliasing"] = invalid;
            Write(path, PreparedResources::JsonText(document));
            reject("AntiAliasing");
        }
        document["AntiAliasing"] = "Off";
        document["Version"] = 3;
        Write(path, PreparedResources::JsonText(document));
        reject("Version");
        Check(fs::remove(path), "Cannot remove packaged settings");
        reject("ProjectSettings.json");

        std::cout << "Rejected invalid settings and preserved startup scene settings\n";
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}

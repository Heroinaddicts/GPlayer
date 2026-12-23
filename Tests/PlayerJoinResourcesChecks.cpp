#include "Client/JoinResources.h"
#include "GRuntimeExport.h"
#include "PlayerFixture.h"
#include "PreparedProjectSettings.h"
#include "RuntimeBuiltinResources.h"
#include <array>
#include <chrono>
#include <iostream>
#include <random>
#include <thread>

namespace {
namespace fs = std::filesystem;
using Ref = GRuntime::ResourceReference;
using PlayerFixture::Write;
constexpr auto Guid = "aaaa1234567890123456789012345678";

void Check(bool ok, const std::string& detail) {
    if (!ok) throw std::runtime_error(detail);
}

struct Assets {
    fs::path Root = fs::temp_directory_path() / ("gs-package-join-" + std::to_string(std::random_device{}()));
    Assets() { Check(fs::create_directory(Root), "Cannot create isolated package"); }
    ~Assets() { std::error_code ec; fs::remove_all(Root, ec); }
    fs::path Path(unsigned id) const { return Root / "Artifact" / PreparedResources::ArtifactFilename(Guid, id); }
    static std::string Bytes(unsigned id) { return "prepared-" + std::to_string(id); }

    void Build() const {
        PlayerFixture::WriteStartupScene(Root);
        GRuntime::RuntimeProjectSettings settings;
        settings.NextTagID = 2;
        settings.Tags.push_back({1, "Team"});
        Write(Root / "ProjectSettings.json", PreparedResources::JsonText(ProjectSettingsFormat::EncodeDocument(settings)));
        Json::Value manifest;
        std::ifstream(Root / "Player.json") >> manifest;
        const auto add = [&](unsigned id, std::initializer_list<unsigned> targets) {
            Json::Value item;
            item["Guid"] = Guid;
            item["LocalID"] = id;
            item["SourcePath"] = "Unit" + std::to_string(id) + ".prefab";
            item["Size"] = Json::UInt64(Bytes(id).size());
            item["Type"] = static_cast<unsigned>(eAssetType::Prefab);
            item["DataVersion"] = PreparedResources::CurrentDataVersion(eAssetType::Prefab);
            item["Descriptor"]["Format"] = "GameSproutPrefab";
            item["Descriptor"]["Encoding"] = "BinaryValueLE1";
            item["Dependencies"] = Json::Value(Json::arrayValue);
            for (const auto target : targets) {
                Json::Value edge;
                edge["Guid"] = Guid;
                edge["LocalID"] = target;
                item["Dependencies"].append(edge);
            }
            manifest["Artifacts"].append(item);
            if (id != 5) Write(Path(id), Bytes(id));
        };
        add(1, {2, 3});
        add(2, {3});
        add(3, {1});
        add(4, {3});
        add(5, {}); // Missing and unreachable from the requested roots.
        Write(Root / "Player.json", PreparedResources::JsonText(manifest));
    }
};

bool Finish(GPlayer::JoinResources& loader, std::string& error) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    bool done = false;
    do {
        Check(std::chrono::steady_clock::now() < until, "Task completion not delivered");
        if (!loader.Poll(done, error)) return false;
        if (!done) std::this_thread::yield();
    } while (!done);
    return true;
}

void Exercise(const char* sdk, std::string_view scenario) {
    Assets assets;
    assets.Build();
    GPlayer::Package package;
    std::string error;
    Check(package.Open(assets.Root, error), error);
    std::unique_ptr<GRuntime::IGRuntime> runtime(Export(sdk));
    Check(bool(runtime), "Cannot load matching Runtime");
    runtime->SetResourceProvider(&package);
    const auto original = runtime->GetProjectSettings();
    GRuntime::RuntimeProjectSettings staged;
    Check(package.ReadProjectSettings(staged, error) && staged != original, error);
    const std::array roots{Ref{Guid, 1}, Ref{Guid, 2}, Ref{"AAAA1234567890123456789012345678", 1},
        GRuntime::GetBuiltinMeshReference(GRuntime::PrimitiveType::Cube)};
    const auto resident = [&](unsigned id) {
        GRuntime::PrefabData data;
        std::string reason;
        return package.LoadPrefab({Guid, id}, data, reason) &&
            std::string(data.Bytes.begin(), data.Bytes.end()) == Assets::Bytes(id);
    };
    GPlayer::JoinResources loader(package, *runtime, staged);
    GRuntime::IRuntimeResourceProvider& provider = package;
    Check(!provider.IsMissing(roots.back()) && provider.IsMissing({GRuntime::BuiltinMeshGuid, 99}),
        "Builtin primitive lookup used the local artifact catalog");
    Check(!resident(1), "Read a resource before initial load");
    if (scenario == "Failure") Write(assets.Path(3), "bad");
    Check(loader.Begin(roots, error), error);
    Check(runtime->GetProjectSettings() == original, "Settings applied during submission");
    if (scenario == "Cancel") {
        loader.Cancel();
        loader.Cancel();
        bool done = true;
        Check(!loader.Poll(done, error) && !done && !resident(1), "Cancelled batch published");
        GPlayer::JoinResources old(package, *runtime, staged);
        Check(old.Begin(roots, error), error);
        GPlayer::JoinResources fresh(package, *runtime, staged);
        Check(!Finish(old, error) && !resident(1) && runtime->GetProjectSettings() == original,
            "Obsolete join modified the replacement");
        Check(fresh.Begin({}, error) && Finish(fresh, error) && runtime->GetProjectSettings() == staged,
            "Empty tree failed to publish settings");
    } else if (scenario == "Failure") {
        Check(!Finish(loader, error) && error.find(Guid) != std::string::npos,
            "Truncated dependency not diagnosed");
        Check(!resident(1) && !resident(2) && runtime->GetProjectSettings() == original,
            "Failed batch published partial results");
    } else {
        Check(scenario == "Resident", "Unknown test case");
        Check(Finish(loader, error), error);
        Check(runtime->GetProjectSettings() == staged, "Initial configuration not applied");
        const auto first = loader.Progress();
        Check(first == 3 * Assets::Bytes(1).size() + 1, "Incorrect closure, progress or duplicated read");
        for (unsigned id : {1, 2, 3}) {
            Check(fs::remove(assets.Path(id)), "Cannot remove local artifact");
            Check(resident(id), "Resident read depended on a file");
        }
        Check(!resident(4), "Unrequested resource read from disk");
        auto changed = staged;
        changed.AntiAliasing = GRuntime::AntiAliasingMode::SSAA2x;
        Check(runtime->SetProjectSettings(changed, error), error);
        const std::array extra{Ref{Guid, 4}};
        Check(loader.Begin(extra, error) && Finish(loader, error), error);
        Check(fs::remove(assets.Path(4)) && resident(4) && resident(3), "Incremental residency failed");
        Check(runtime->GetProjectSettings() == changed, "Configuration applied twice");
        Check(loader.Progress() == first + Assets::Bytes(4).size() + 1, "Read a resident dependency again");
        Check(loader.Begin(roots, error) && Finish(loader, error), "Repeated request attempted disk access");
    }
}
}

int main(int argc, char** argv) {
    try {
        Check(argc == 3, "Pass Runtime directory and scenario");
        Exercise(argv[1], argv[2]);
        std::cout << "PASS local resource loading " << argv[2] << '\n';
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}

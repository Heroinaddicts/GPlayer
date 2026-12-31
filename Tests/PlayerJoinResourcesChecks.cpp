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
        Json::Value dependency;
        dependency["Guid"] = Guid;
        dependency["LocalID"] = 1;
        manifest["Artifacts"][0]["Dependencies"].append(dependency);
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

void Plan() {
    Assets assets;
    assets.Build();
    GPlayer::Package package;
    std::string error;
    Check(package.Open(assets.Root, error), error);
    auto session = package.BeginJoin();
    const auto cube = GRuntime::GetBuiltinMeshReference(GRuntime::PrimitiveType::Cube);
    const Ref invalid{GRuntime::BuiltinMeshGuid, 99};
    const std::array roots{cube, Ref{Guid, 1}};
    Check(session->Contains(cube) &&
        session->Contains(GRuntime::GetBuiltinMeshReference(GRuntime::PrimitiveType::Quad)),
        "A builtin mesh would schedule an empty background plan");
    Check(!session->Contains(invalid) && !session->Contains(roots.back()), "Skipped an unprepared resource");
    PreparedResources::ReadPlan plan;
    Check(session->PrepareReadPlan(roots, plan, {}, error), error);
    Check(plan.Entries.size() == 3, "Mixed plan included a builtin mesh or missed a dependency");
    PreparedResources::ResidentResources batch;
    Check(PreparedResources::ReadPrepared(plan, batch, {}, {}, error) &&
        package.InstallResidentResources(*session, std::move(batch), error), error);
    Check(session->Contains(cube) && session->Contains({"AAAA1234567890123456789012345678", 3}),
        "A builtin or a resident dependency still requires a plan");
    Check(!session->PrepareReadPlan(std::array{invalid}, plan, {}, error) &&
        error.find(GRuntime::BuiltinMeshGuid) != std::string::npos, "Invalid builtin escaped validation");
}

void TexturePrefetch() {
    Assets assets;
    assets.Build();
    const Ref id{Guid, 6};
    const auto path = assets.Path(6);
    const std::string bytes = "abcdefghijklmnopqrst";
    Write(path, bytes);
    std::string error;
    Json::Value manifest, item;
    std::ifstream(assets.Root / "Player.json") >> manifest;
    item["Guid"] = Guid;
    item["LocalID"] = 6;
    item["Type"] = static_cast<unsigned>(eAssetType::Texture);
    item["DataVersion"] = PreparedResources::CurrentDataVersion(eAssetType::Texture);
    item["Size"] = Json::UInt64(bytes.size());
    item["Dependencies"] = Json::Value(Json::arrayValue);
    Check(ProjectSettingsFormat::Parse(R"({"Encoding":"RawBytes","Format":"RGBA8","Width":2,"Height":2,
        "Mips":[{"Width":2,"Height":2,"RowPitch":8,"Offset":0,"Size":16},
                {"Width":1,"Height":1,"RowPitch":4,"Offset":16,"Size":4}],
        "Settings":{"ColorSpace":"Linear","FilterMode":"Trilinear","Anisotropy":4}})",
        item["Descriptor"], error), error);
    manifest["Artifacts"].append(item);
    Write(assets.Root / "Player.json", PreparedResources::JsonText(manifest));

    GPlayer::Package package;
    GRuntime::IRuntimeResourceProvider& provider = package;
    auto* uploads = dynamic_cast<GRuntime::ITextureUploadSourceProvider*>(&provider);
    Check(uploads != nullptr, "Package did not expose the optional texture upload provider");
    GRuntime::TexturePrefetchSource file;
    GRuntime::TextureUploadSource source;
    Check(package.Open(assets.Root, error), error);
    // Bind every field of the SDK's file descriptor, so extending its aggregate breaks this check.
    const auto& [filePath, size, width, height, srgb, sampler, format, dimension, levels, mips] = file;
    Check(provider.ResolveTexturePrefetch(id, file) && fs::u8path(filePath) == path && size == bytes.size() &&
        width == 2 && height == 2 && !srgb && sampler.MaxAnisotropy == 4 &&
        format == GRuntime::TexturePixelFormat::RGBA8 && dimension == GRuntime::TextureDimension::Texture2D &&
        levels == 2 && mips.size() == 2 && mips[1].Offset == 16, "File prefetch descriptor changed");
    Check(uploads->ResolveTextureUploadSource(id, source) && source.ArtifactPath == filePath &&
        !source.ArtifactBytes && source.ArtifactSize == size && source.MipLevels == levels &&
        source.Subresources.size() == mips.size(), "File upload changed or duplicated the source");
    const auto diskRevision = provider.GetResourceRevision(id);
    const auto previous = package.BeginJoin();
    Check(!provider.ResolveTexturePrefetch(id, file) && filePath.empty() && !size && mips.empty() &&
        !uploads->ResolveTextureUploadSource(id, source) && source.ArtifactPath.empty() &&
        !source.ArtifactBytes && !source.ArtifactSize && source.Subresources.empty(),
        "Unprepared join texture fell back to disk");
    Check(provider.GetResourceRevision(id) != diskRevision, "A file request survived the switch to resident data");

    const auto read = [&](const auto& session, const Ref& root) {
        PreparedResources::ReadPlan plan;
        PreparedResources::ResidentResources batch;
        Check(session->PrepareReadPlan(std::array{root}, plan, {}, error) &&
            PreparedResources::ReadPrepared(plan, batch, {}, {}, error), error);
        return batch;
    };
    auto stale = read(previous, id);
    const auto current = package.BeginJoin();
    Check(!package.InstallResidentResources(*previous, std::move(stale), error) && !error.empty(),
        "An obsolete join published a texture");
    auto batch = read(current, id);
    const auto reject = [&](auto corrupt) {
        auto bad = batch;
        corrupt(bad.begin()->second);
        Check(!package.InstallResidentResources(*current, std::move(bad), error) && !error.empty() &&
            !uploads->ResolveTextureUploadSource(id, source), "Invalid resident texture became available");
    };
    reject([](auto& data) { ++data.DataVersion; });
    reject([](auto& data) { data.Type = eAssetType::Prefab; });
    reject([](auto& data) { data.Descriptor["Width"] = 1; });
    reject([](auto& data) { data.Bytes = std::make_shared<const std::vector<std::uint8_t>>(4); });

    std::weak_ptr<const std::vector<std::uint8_t>> storage = batch.begin()->second.Bytes;
    Check(package.InstallResidentResources(*current, std::move(batch), error), error);
    Check(!provider.ResolveTexturePrefetch(id, file) && filePath.empty() && !size,
        "File prefetch exposed a resident texture while its original file still existed");
    Check(fs::remove(path), "Cannot remove texture file");
    const auto revision = provider.GetResourceRevision(id);
    Check(uploads->ResolveTextureUploadSource(id, source) && source.ArtifactBytes && source.ArtifactBytes == storage.lock() &&
        source.ArtifactPath.empty() && source.ArtifactSize == bytes.size() && !source.SRGB &&
        source.Sampler.MaxAnisotropy == 4 && source.MipLevels == 2 && source.Subresources.size() == 2 &&
        source.Subresources[1].Offset == 16, "Invalid resident mip chain or copied bytes");
    Check(package.InstallResidentResources(*current, read(current, {Guid, 1}), error), error);
    package.CancelJoin(*previous);
    GRuntime::TextureUploadSource again;
    Check(provider.GetResourceRevision(id) == revision && uploads->ResolveTextureUploadSource(id, again) &&
        again.ArtifactBytes == source.ArtifactBytes, "An unrelated batch or stale cancel invalidated a texture");
    GRuntime::TextureRenderData texture;
    Check(provider.LoadTexture(id, texture, error) && texture.MipLevels == 2 &&
        std::string(texture.Pixels.begin(), texture.Pixels.end()) == bytes, "Synchronous fallback changed resident bytes");

    Write(path, std::string(bytes.size(), 'z'));
    package.CancelJoin(*current);
    Check(provider.GetResourceRevision(id) != revision && !provider.ResolveTexturePrefetch(id, file) &&
        !uploads->ResolveTextureUploadSource(id, again) &&
        !again.ArtifactBytes && again.ArtifactPath.empty() && !provider.LoadTexture(id, texture, error) &&
        !error.empty() && texture.Pixels.empty(), "Cancelled join reused a stale source or disk copy");
    Check(!storage.expired() && source.ArtifactBytes->back() == 't', "Outstanding texture source lost its bytes");
    source = {};
    Check(storage.expired(), "Cancelled join retained texture storage");

    const auto next = package.BeginJoin();
    Check(package.InstallResidentResources(*next, read(next, id), error) &&
        uploads->ResolveTextureUploadSource(id, source) && source.ArtifactBytes &&
        source.ArtifactBytes->back() == 'z', "New join reused the previous payload");
    const auto beforeOpen = provider.GetResourceRevision(id);
    storage = source.ArtifactBytes;
    Check(!package.Open(assets.Root / "missing", error) && provider.GetResourceRevision(id) == beforeOpen,
        "Failed reopen invalidated a valid join");
    Check(package.Open(assets.Root, error) && provider.GetResourceRevision(id) != beforeOpen &&
        uploads->ResolveTextureUploadSource(id, source) && !source.ArtifactBytes &&
        fs::u8path(source.ArtifactPath) == path && storage.expired(), "Reopen did not retire the resident source");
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
    if (scenario == "Startup" || scenario == "MissingScene") {
        const auto startup = package.FirstSceneReference();
        const auto file = assets.Root / "Artifact" / PreparedResources::ArtifactFilename(startup.Guid, startup.LocalID);
        if (scenario == "MissingScene") {
            Check(fs::remove(file) && loader.Begin(std::array{startup}, error), error);
            Check(!Finish(loader, error) && error.find(startup.Guid) != error.npos && !resident(1) &&
                  runtime->GetProjectSettings() == original, "Missing scene was not rejected atomically");
            return;
        }
        Check(loader.Begin(std::array{startup}, error) && Finish(loader, error), error);
        Check(fs::remove(file) && fs::remove(assets.Path(1)) && resident(1) && !resident(4),
              "Startup dependency closure was not isolated");
        GRuntime::IScene* scene = nullptr;
        Check(package.LoadFirstScene(*runtime, scene, error) && scene && scene->GetChildCount(), error);
        Check(resident(1) && resident(4), "Lost resident or dynamic local prefab after startup");
        loader.Cancel();
        Check(!resident(1) && !resident(4), "Cancelled startup still granted artifact access");
        return;
    }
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
            "Empty resource plan failed to publish settings");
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
        bool done = false;
        Check(loader.Begin(roots, error) && loader.Poll(done, error) && done,
            "A resident root with builtin meshes stalled local preparation");
    }
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--texture-prefetch") {
            TexturePrefetch();
            std::cout << "PASS packaged texture prefetch sources\n";
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--plan") {
            Plan();
            std::cout << "PASS local resource planning\n";
            return 0;
        }
        Check(argc == 3, "Pass Runtime directory and scenario");
        Exercise(argv[1], argv[2]);
        std::cout << "PASS local resource loading " << argv[2] << '\n';
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}

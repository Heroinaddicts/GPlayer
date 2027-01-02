#include "../PlayerFixture.h"
#include "PreparedProjectSettings.h"
#include "PreparedConfig.h"
#include <iostream>
#include <string_view>

namespace {
// Local scene instances share one prepared mesh.
Json::Value MeshRef() {
    Json::Value ref;
    ref["Guid"] = "a9dccaec0efe4b41876aacd10835c2a8";
    ref["LocalID"] = Json::UInt64(17);
    return ref;
}

void WriteMesh(const std::filesystem::path& directory, Json::Value& manifest) {
    const float vertices[] = {0,0,0, 0,0,1, 1,0,0, 0,0,1, 0,1,0, 0,0,1};
    const std::uint32_t indices[] = {0, 1, 2};
    std::string bytes(reinterpret_cast<const char*>(vertices), sizeof(vertices));
    bytes.append(reinterpret_cast<const char*>(indices), sizeof(indices));
    auto mesh = MeshRef();
    mesh["Type"] = static_cast<unsigned>(eAssetType::Mesh);
    mesh["DataVersion"] = PreparedResources::CurrentDataVersion(eAssetType::Mesh);
    mesh["Size"] = Json::UInt64(bytes.size());
    auto& descriptor = mesh["Descriptor"];
    descriptor["Encoding"] = "RawBytes";
    descriptor["VertexCount"] = 3u;
    descriptor["VertexStride"] = 24u;
    descriptor["IndexCount"] = 3u;
    descriptor["IndexFormat"] = "UInt32";
    descriptor["IndexOffset"] = Json::UInt64(sizeof(vertices));
    descriptor["BlendShapes"] = Json::Value(Json::arrayValue);
    descriptor["Bones"] = Json::Value(Json::arrayValue);
    auto& section = descriptor["SubMeshes"][0];
    section["FirstIndex"] = 0u;
    section["IndexCount"] = 3u;
    section["MaterialSlot"] = 0u;
    for (unsigned i = 0; i < 2; ++i) {
        Json::Value attribute;
        attribute["Semantic"] = i ? "Normal" : "Position";
        attribute["Format"] = "Float32x3";
        attribute["Offset"] = i * 12u;
        descriptor["VertexAttributes"].append(attribute);
    }
    const auto file = PreparedResources::ArtifactFilename(mesh["Guid"].asString(), mesh["LocalID"].asUInt64());
    PlayerFixture::Write(directory / "Artifact" / file, bytes);
    manifest["Artifacts"].append(mesh);
}

void WriteReplicationScene(const std::filesystem::path& directory, bool withMesh) {
    constexpr auto sceneGuid = "abc12345678901234567890123456789";
    auto scene = SceneDocument::CreateDefault("Replication");
    auto& camera = scene["Objects"][0];
    camera["Components"][0]["ID"] = Json::UInt64(2);
    camera["Components"][1]["ID"] = Json::UInt64(3);

    // Project modules find the local test root by name. No script is attached.
    Json::Value hero(Json::objectValue);
    hero["Name"] = "Hero";
    hero["ID"] = Json::UInt64(10);
    hero["ParentID"] = Json::UInt64(0);
    hero["TagID"] = Json::UInt64(1);
    hero["Active"] = true;
    auto transform = camera["Components"][0];
    transform["ID"] = Json::UInt64(11);
    transform["Position"][2] = 0.0;
    hero["Components"].append(transform);
    scene["Objects"].append(hero);

    // The server removes this authored child during its local initialization.
    Json::Value startupOnly(Json::objectValue);
    startupOnly["Name"] = "StartupOnly";
    startupOnly["ID"] = Json::UInt64(14);
    startupOnly["ParentID"] = hero["ID"];
    startupOnly["TagID"] = Json::UInt64(1);
    startupOnly["Active"] = true;
    auto childTransform = transform;
    childTransform["ID"] = Json::UInt64(15);
    startupOnly["Components"].append(childTransform);
    scene["Objects"].append(startupOnly);
    Json::UInt64 next = 16;
    for (unsigned i = 0; i < 2; ++i) {
        auto child = startupOnly;
        child["Name"] = "MeshChild" + std::to_string(i);
        child["ID"] = next++;
        child["Components"][0]["ID"] = next++;
        if (withMesh) {
            Json::Value mesh;
            mesh["ID"] = next++;
            mesh["Type"] = "GRuntime.Mesh";
            mesh["Mesh"] = MeshRef();
            child["Components"].append(mesh);
        }
        scene["Objects"].append(std::move(child));
    }
    scene["NextObjectID"] = next;
    std::string error;
    if (!SceneDocument::Validate(scene, error)) throw std::runtime_error(error);

    Json::Value envelope;
    envelope["Format"] = "GameSproutDocument";
    envelope["Data"] = std::move(scene);
    std::vector<std::uint8_t> bytes;
    if (!ObjectDocumentBinary::Encode(envelope, bytes)) throw std::runtime_error("Cannot encode replication scene");
    std::filesystem::create_directories(directory / "Artifact");
    PlayerFixture::Write(directory / "Artifact" / PreparedResources::ArtifactFilename(sceneGuid, 1),
                         {reinterpret_cast<const char*>(bytes.data()), bytes.size()});

    Json::Value item, manifest;
    item["Guid"] = sceneGuid;
    item["LocalID"] = Json::UInt64(1);
    manifest["Version"] = 1;
    manifest["GameLogic"] = true;
    manifest["Headless"] = true;
    manifest["Scenes"].append(item);
    item["Type"] = static_cast<unsigned>(eAssetType::Scene);
    item["DataVersion"] = PreparedResources::CurrentDataVersion(eAssetType::Scene);
    item["Size"] = Json::UInt64(bytes.size());
    item["Descriptor"]["Format"] = envelope["Format"];
    item["Descriptor"]["Encoding"] = "BinaryValueLE1";
    manifest["Artifacts"].append(item);
    if (withMesh) WriteMesh(directory, manifest);
    PlayerFixture::Write(directory / "Player.json", PreparedResources::JsonText(manifest));
}
}

int main(int argc, char** argv) {
    try {
        const bool withMesh = argc == 3 && std::string_view(argv[2]) == "--replication-assets";
        const bool replication = withMesh || (argc == 3 && std::string_view(argv[2]) == "--replication");
        const bool config = argc == 3 && std::string_view(argv[2]) == "--config";
        if (argc != 2 && !replication && !config) return 1;
        const auto directory = std::filesystem::path(argv[1]) / "Game";
        std::filesystem::create_directories(directory);
        if (replication) WriteReplicationScene(directory, withMesh);
        else PlayerFixture::WriteStartupScene(directory, true);
        if (config) {
            const auto path = directory / "Player.json";
            Json::Value manifest;
            std::ifstream(path) >> manifest;
            std::string bytes("GSCFG001");
            bytes.append(32, '\0').append("\1\0\0\0Q", 5);
            manifest["Config"] = PreparedResources::ConfigRecord(
                {reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()});
            std::filesystem::create_directory(directory / "Config");
            PlayerFixture::Write(directory / "Config" / "Config.bin", bytes);
            PlayerFixture::Write(path, PreparedResources::JsonText(manifest));
        }
        PlayerFixture::Write(directory / "Server.json", R"({"buildId":"b102","hostProtocol":1})");
        GRuntime::RuntimeProjectSettings settings;
        settings.Tags.push_back({1, "Player"});
        settings.NextTagID = 2;
        PlayerFixture::Write(directory / "ProjectSettings.json",
            PreparedResources::JsonText(ProjectSettingsFormat::EncodeDocument(settings)));
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}

#include "../PlayerFixture.h"
#include "PreparedProjectSettings.h"
#include <iostream>
#include <string_view>

namespace {
Json::Value Script(Json::UInt64 fileID, Json::UInt64 instanceID, const char* guid) {
    Json::Value script(Json::objectValue);
    script["ID"] = fileID;
    script["Type"] = "GRuntime.ScriptComponent";
    script["InstanceID"] = instanceID;
    script["ScriptTypeID"] = guid;
    script["Source"]["Guid"] = guid;
    script["Source"]["LocalID"] = Json::UInt64(1);
    script["Enabled"] = true;
    script["Fields"] = Json::Value(Json::objectValue);
    return script;
}

// A dependency shared by the first and last object pages. The startup
// scene is removed from each replicated client's package by the driver.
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
    constexpr auto rulesGuid = "100112233445566778899aabbccddeef";
    constexpr auto displayGuid = "200112233445566778899aabbccddeef";
    auto scene = SceneDocument::CreateDefault("Replication");
    auto& camera = scene["Objects"][0];
    camera["Components"][0]["ID"] = Json::UInt64(2);
    camera["Components"][1]["ID"] = Json::UInt64(3);

    // Keep the local camera separate from the replicated scene root.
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
    hero["Components"].append(Script(12, 1, rulesGuid));
    hero["Components"].append(Script(13, 2, displayGuid));
    scene["Objects"].append(hero);

    // The server removes this authored child before the first snapshot.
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
    // Cross multiple initial batches. The first player update must already
    // see the last child, even on a delayed or lossy route.
    Json::UInt64 next = 16;
    for (unsigned i = 0; i < 129; ++i) {
        auto child = startupOnly;
        child["Name"] = "BatchChild" + std::to_string(i);
        child["ID"] = next++;
        child["Components"][0]["ID"] = next++;
        if (withMesh && (i == 0 || i == 128)) {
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
        if (argc != 2 && !replication) return 1;
        const auto directory = std::filesystem::path(argv[1]) / "Game";
        std::filesystem::create_directories(directory);
        if (replication) WriteReplicationScene(directory, withMesh);
        else PlayerFixture::WriteStartupScene(directory, true);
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

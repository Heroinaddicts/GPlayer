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

void WriteReplicationScene(const std::filesystem::path& directory) {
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
    // A joining client must remove its local copy when applying that snapshot.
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
    scene["NextObjectID"] = Json::UInt64(16);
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
    PlayerFixture::Write(directory / "Player.json", PreparedResources::JsonText(manifest));
}
}

int main(int argc, char** argv) {
    try {
        const bool replication = argc == 3 && std::string_view(argv[2]) == "--replication";
        if (argc != 2 && !replication) return 1;
        const auto directory = std::filesystem::path(argv[1]) / "Game";
        std::filesystem::create_directories(directory);
        if (replication) WriteReplicationScene(directory);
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

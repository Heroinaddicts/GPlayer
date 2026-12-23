#pragma once
#include "PlayerPackage.h"
#include "ValueBinary.h"
#include <fstream>
#include <stdexcept>

namespace PlayerFixture {
inline void Write(const std::filesystem::path& path, std::string_view bytes) {
    std::ofstream file(path, std::ios::binary);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    file.close();
    if (!file.good()) throw std::runtime_error("Cannot write " + path.string());
}

inline void WriteStartupScene(const std::filesystem::path& directory, bool headless = false) {
    constexpr auto guid = "abc12345678901234567890123456789";
    Json::Value envelope;
    envelope["Format"] = "GameSproutDocument";
    envelope["Data"] = SceneDocument::CreateDefault(headless ? "Hosted world" : "Player settings");
    envelope["Data"]["Objects"][0]["TagID"] = 1;
    std::vector<std::uint8_t> bytes;
    if (!ObjectDocumentBinary::Encode(envelope, bytes)) throw std::runtime_error("Cannot encode startup scene");
    std::filesystem::create_directory(directory / "Artifact");
    Write(directory / "Artifact" / PreparedResources::ArtifactFilename(guid, 1),
        {reinterpret_cast<const char*>(bytes.data()), bytes.size()});

    Json::Value scene, manifest;
    scene["Guid"] = guid;
    scene["LocalID"] = 1;
    manifest["Version"] = 1;
    manifest["GameLogic"] = headless;
    manifest["Headless"] = headless;
    manifest["Scenes"].append(scene);
    scene["Type"] = static_cast<unsigned>(eAssetType::Scene);
    scene["DataVersion"] = PreparedResources::CurrentDataVersion(eAssetType::Scene);
    scene["Size"] = Json::UInt64(bytes.size());
    scene["Descriptor"]["Format"] = envelope["Format"];
    scene["Descriptor"]["Encoding"] = "BinaryValueLE1";
    if (!headless) scene["Dependencies"] = Json::Value(Json::arrayValue);
    manifest["Artifacts"].append(scene);
    Write(directory / "Player.json", PreparedResources::JsonText(manifest));
}
}

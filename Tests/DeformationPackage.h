#pragma once
#include "PlayerFixture.h"
#include "PreparedProjectSettings.h"
#include "../../Module/Shared/MorphCurveDefinition.h"
#include <bit>
#include <random>

namespace DeformationFixture {
using namespace GRuntime;
using Bytes = std::vector<std::uint8_t>;
namespace fs = std::filesystem;
constexpr auto Guid = "af981234567890abcdef123456789012";
constexpr MorphChannelID Channel = 0x100000007ull;
constexpr MorphChannelID Correction = Channel + 1;
constexpr std::uint64_t OffsetID = 0x200000008ull;
static_assert(PreparedResources::CurrentDataVersion(eAssetType::Mesh) == 6);
const ResourceReference Scene{Guid, 1}, Mesh{Guid, 2}, Skeleton{Guid, 3}, Clip{Guid, 4};
const ResourceReference DisplayMesh{Guid, 5}, DisplayMaterial{Guid, 6}, DisplayTexture{Guid, 7};

inline void Check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

inline Json::Value JsonObject(std::string_view text) {
    Json::Value result;
    std::string error;
    Check(ProjectSettingsFormat::Parse(text, result, error), error);
    return result;
}

inline Bytes Encode(const Json::Value& value) {
    Bytes bytes;
    Check(ObjectDocumentBinary::Encode(value, bytes), "Cannot encode fixture document");
    return bytes;
}

template<class T>
void Append(Bytes& bytes, std::initializer_list<T> data) {
    static_assert(std::endian::native == std::endian::little && sizeof(T) == 4);
    const auto* first = reinterpret_cast<const std::uint8_t*>(data.begin());
    bytes.insert(bytes.end(), first, first + data.size() * sizeof(T));
}

// Use the editor's shared prepared decoders on the authoring inputs. The Player
// must obtain the same values from an independent disk catalog or a join batch.
class Assets final : public PreparedResources::ResourceProvider {
    struct Entry { eAssetType Type; Json::Value Descriptor; PreparedResources::ResidentBytes Data; };
    std::map<std::uint64_t, Entry> Entries;
    void Add(const ResourceReference& ref, eAssetType type, Json::Value descriptor, Bytes bytes) {
        Entries.emplace(ref.LocalID, Entry{type, std::move(descriptor), std::make_shared<const Bytes>(std::move(bytes))});
    }
    bool LocateArtifact(const ResourceReference& ref, eAssetType type, Artifact& out, std::string& error) override {
        if (ref == DisplayMesh || ref == DisplayMaterial || ref == DisplayTexture) ++DisplayReads;
        const auto it = Entries.find(ref.LocalID);
        if (ref.Guid != Guid || it == Entries.end() || it->second.Type != type) {
            error = "Missing synthetic artifact";
            return false;
        }
        const auto& entry = it->second;
        out = {{}, entry.Data->size(), entry.Descriptor, entry.Data};
        return true;
    }

    void AddMesh(MeshCollisionCooker cooker) {
        auto desc = JsonObject(R"({
            "Encoding":"RawBytes","VertexCount":4,"VertexStride":40,"IndexFormat":"UInt32","IndexCount":12,"IndexOffset":160,
            "VertexAttributes":[{"Semantic":"Position","Format":"Float32x3","Offset":0},
                {"Semantic":"Normal","Format":"Float32x3","Offset":12},{"Semantic":"Tangent","Format":"Float32x4","Offset":24}],
            "SubMeshes":[{"FirstIndex":0,"IndexCount":12,"MaterialSlot":0}],"Bones":[],
            "BlendShapes":[
                {"Name":"Lift","SourceKey":"Lift","Mode":"Clamped","MinWeight":0,"MaxWeight":1,"DefaultWeight":0.125,
                    "Targets":[{"Weight":1,"Offset":208,"Count":1}]},
                {"Name":"Adjust","SourceKey":"Adjust","Mode":"LinearExtrapolation","MinWeight":-1,"MaxWeight":2,"DefaultWeight":0,
                    "Targets":[{"Weight":1,"Offset":248,"Count":1}]}]})");
        desc["BlendShapes"][0]["ID"] = Json::UInt64(Channel);
        desc["BlendShapes"][1]["ID"] = Json::UInt64(Correction);
        Bytes bytes;
        for (const Vector3 v : {Vector3{-1,0,-1}, Vector3{1,0,-1}, Vector3{0,0,1}, Vector3{0,2,0}})
            Append<float>(bytes, {v.X,v.Y,v.Z, 0,1,0, 1,0,0,1});
        Append<std::uint32_t>(bytes, {0,1,2, 0,3,1, 1,3,2, 2,3,0});
        if (cooker.Cook) {
            std::string error;
            Check(cooker.Cook({bytes,4,40,12,0,160}, Collision, error), error);
            Check(!Collision.Triangle.empty() && !Collision.Convex.empty(), "Missing native collision data");
        }
        Append<std::uint32_t>(bytes, {3});
        Append<float>(bytes, {0,1,0, 0,0,0, 0,0,0});
        Append<std::uint32_t>(bytes, {3});
        Append<float>(bytes, {1,0,0, 0,0,0, 0,0,0});
        const auto appendCollision = [&](const char* name, const Bytes& data) {
            if (data.empty()) return;
            auto& range = desc["Collision"][name];
            range["Offset"] = Json::UInt64(bytes.size());
            range["Size"] = Json::UInt64(data.size());
            bytes.insert(bytes.end(), data.begin(), data.end());
        };
        appendCollision("Triangle", Collision.Triangle);
        appendCollision("Convex", Collision.Convex);
        Add(Mesh, eAssetType::Mesh, std::move(desc), std::move(bytes));
    }

    void AddMotion(bool skeletalOnly) {
        const auto skeleton = JsonObject(R"({"Nodes":[{"Path":"/joint","Name":"Joint","Parent":-1,
            "Transform":{"Translation":[0,0,0],"Rotation":[0,0,0,1],"Scale":[1,1,1]}}]})");
        Add(Skeleton, eAssetType::Skeleton, JsonObject(R"({"Encoding":"BinaryValueLE1"})"), Encode(skeleton));
        auto desc = JsonObject(R"({"Encoding":"RawBytes","Duration":1,"SampleRate":1,
            "FrameCount":2,"Tracks":["/joint"],"MorphTracks":[],"Events":[],
            "RootMotion":{"NodePath":"","Offset":88,"Count":0}})");
        desc["Format"] = MorphCurveDefinition::Format;
        desc["Layout"] = MorphCurveDefinition::Layout;
        Bytes bytes;
        for (float time : {0.f, 1.f}) Append<float>(bytes, {time, time*4,0,0, 0,0,0,1, 1,1,1});
        if (!skeletalOnly) {
            auto& track = desc["MorphTracks"][0];
            track["Target"] = "LiftTarget";
            track["Channel"] = Json::UInt64(Channel);
            track["Reference"] = 0.1;
            track["Relative"] = true;
            track["Offset"] = Json::UInt64(bytes.size());
            track["Count"] = 2u;
            for (float time : {0.f, 1.f}) {
                Append<float>(bytes, {time, time == 0 ? .1f : .5f, 0, 0});
                Append<std::uint32_t>(bytes, {static_cast<unsigned>(MorphInterpolation::Linear)});
            }
        }
        Add(Clip, eAssetType::AnimationClip, std::move(desc), std::move(bytes));
    }

public:
    unsigned DisplayReads = 0;
    CookedMeshCollisionData Collision;
    explicit Assets(bool skeletalOnly, MeshCollisionCooker cooker = {}) {
        AddMesh(cooker);
        AddMotion(skeletalOnly);
    }
    bool IsMissing(const ResourceReference& ref) override { return ref.Guid != Guid || !Entries.contains(ref.LocalID); }
    std::uint64_t GetRevision() const override { return 1; }

    void Save(const fs::path& directory, Json::Value document, bool server, const RuntimeProjectSettings& settings) {
        Json::Value envelope;
        envelope["Format"] = "GameSproutDocument";
        envelope["Data"] = std::move(document);
        Add(Scene, eAssetType::Scene, JsonObject(R"({"Encoding":"BinaryValueLE1","Format":"GameSproutDocument"})"), Encode(envelope));
        auto manifest = JsonObject(R"({"Version":1,"Scenes":[],"Artifacts":[]})");
        manifest["GameLogic"] = server;
        manifest["Headless"] = server;
        fs::create_directory(directory / "Artifact");
        for (const auto& [id, entry] : Entries) {
            Json::Value item;
            item["Guid"] = Guid;
            item["LocalID"] = Json::UInt64(id);
            if (id == Scene.LocalID) manifest["Scenes"].append(item);
            else if (!server) manifest["Artifacts"][0]["Dependencies"].append(item);
            if (!server) item["Dependencies"] = Json::Value(Json::arrayValue);
            item["Type"] = static_cast<unsigned>(entry.Type);
            item["DataVersion"] = PreparedResources::CurrentDataVersion(entry.Type);
            item["Size"] = Json::UInt64(entry.Data->size());
            item["Descriptor"] = entry.Descriptor;
            manifest["Artifacts"].append(item);
            PlayerFixture::Write(directory / "Artifact" / PreparedResources::ArtifactFilename(Guid, id),
                {reinterpret_cast<const char*>(entry.Data->data()), entry.Data->size()});
        }
        PlayerFixture::Write(directory / "Player.json", PreparedResources::JsonText(manifest));
        PlayerFixture::Write(directory / "ProjectSettings.json", PreparedResources::JsonText(ProjectSettingsFormat::EncodeDocument(settings)));
    }
};

struct Directory {
    fs::path Path = fs::temp_directory_path() / ("gs-player-deform-" + std::to_string(std::random_device{}()));
    Directory() { Check(fs::create_directory(Path), "Cannot create package directory"); }
    ~Directory() { std::error_code ec; fs::remove_all(Path, ec); }
};
}

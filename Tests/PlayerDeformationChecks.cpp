#include "DeformationPackage.h"
#include "GRuntimeExport.h"
#include "RuntimeMorphDriver.h"
#include "RuntimeSurfaceBinding.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>

namespace {
using namespace DeformationFixture;

bool Near(double actual, double expected) { return std::abs(actual - expected) < 0.0001; }

void CheckAssets(IRuntimeResourceProvider& provider, bool server) {
    std::string error;
    MeshRenderData mesh;
    Check(provider.LoadMesh(Mesh, mesh, error), error);
    Check(mesh.Bytes.size() == 208 && mesh.TangentOffset == 24 && mesh.MorphChannels.size() == 2,
        "Prepared geometry swallowed a morph or collision segment");
    const auto& channel = mesh.MorphChannels.front();
    Check(channel.ID == Channel && channel.Mode == MorphEvaluationMode::Clamped &&
        Near(channel.DefaultWeight, .125) && channel.Targets.size() == 1,
        "Lost a 64-bit channel identity or its default");
    const auto segment = ResolveMorphSegment(channel, .5f);
    Check(Near(SampleMorphDelta(channel, segment, 3).Position.Y, .5) &&
        Near(SampleMorphDelta(channel, segment, 0).Position.Y, 0), "Wrong sparse vertex mapping");
    const auto& adjust = mesh.MorphChannels.back();
    Check(adjust.ID == Correction && adjust.Mode == MorphEvaluationMode::LinearExtrapolation,
        "Lost prepared extrapolation mode");
    const auto x = [&](float w) { return SampleMorphDelta(adjust, ResolveMorphSegment(adjust, w), 3).Position.X; };
    Check(Near(x(-2), -1) && Near(x(-.5f), -.5) && Near(x(1.5f), 1.5) && Near(x(3), 2) &&
        Near(SampleMorphDelta(channel, ResolveMorphSegment(channel, 1.5f), 3).Position.Y, 1),
        "Prepared mesh changed channel limits or extrapolation");
    SkeletonData rig;
    AnimationClipData clip;
    Check(provider.LoadSkeleton(Skeleton, rig, error) && provider.LoadAnimationClip(Clip, clip, error), error);
    Check(rig.Nodes.size() == 1 && rig.Nodes.front().Path == "/joint" &&
        clip.Tracks.size() == 1 && clip.Tracks.front() == rig.Nodes.front().Path && clip.Frames.size() == 2 &&
        clip.Frames.back().Poses.size() == 1 && Near(clip.Frames.back().Poses.front().Position.X, 4),
        "Skeletal animation was not preserved");
    if (server) {
        Check(clip.MorphTracks.empty(), "The logic-only clip needs no visual track");
    } else {
        Check(clip.MorphTracks.size() == 1 && clip.MorphTracks.front().Channel == Channel &&
            clip.MorphTracks.front().Keys.size() == 2 && Near(clip.MorphTracks.front().Keys.back().Value, .5),
            "Lost prepared morph keys");
    }
}

void InstallJoin(GPlayer::Package& package, const fs::path& directory) {
    std::string error;
    const auto session = package.BeginJoin();
    PreparedResources::ReadPlan plan;
    PreparedResources::ResidentResources batch;
    Check(session->PrepareReadPlan(std::array{package.FirstSceneReference()}, plan, {}, error), error);
    Check(plan.Entries.size() == 4, "Startup plan omitted or duplicated a shared dependency");
    Check(PreparedResources::ReadPrepared(plan, batch, {}, {}, error), error);
    Check(package.InstallResidentResources(*session, std::move(batch), error), error);
    // Keep the storage inaccessible even after LoadFirstScene removes the join restriction.
    fs::rename(directory / "Artifact", directory / "Offline");
}

void CheckCatalog(bool server) {
    Directory directory;
    Assets source(server);
    CheckAssets(source, server);
    source.Save(directory.Path, SceneDocument::CreateDefault("Assets"), server, {});
    GPlayer::Package package;
    std::string error;
    Check(package.Open(directory.Path, error), error);
    CheckAssets(package, server);
    if (server) return;
    InstallJoin(package, directory.Path);
    CheckAssets(package, false);
    // A reopened package must not retain old resident bytes or accept a bad range.
    fs::rename(directory.Path / "Offline", directory.Path / "Artifact");
    const auto manifestPath = directory.Path / "Player.json";
    Json::Value manifest;
    std::ifstream(manifestPath) >> manifest;
    const auto reject = [&] {
        PlayerFixture::Write(manifestPath, PreparedResources::JsonText(manifest));
        Check(package.Open(directory.Path, error), error);
        MeshRenderData output;
        error.clear();
        Check(!package.LoadMesh(Mesh, output, error) && !error.empty() && output.MorphChannels.empty(),
            "Invalid morph metadata survived catalog reload");
    };
    auto& shape = manifest["Artifacts"][1]["Descriptor"]["BlendShapes"][0];
    shape.removeMember("Mode");
    reject();
    shape["Mode"] = "Invalid";
    reject();
    shape["Mode"] = "Clamped";
    shape["Targets"][0]["Offset"] = 207u;
    reject();
}

IMeshRendererComponent& Renderer(IScene& scene, const char* name) {
    auto* object = scene.FindChild(name);
    auto* renderer = object ? object->GetComponent<IMeshRendererComponent>() : nullptr;
    Check(renderer != nullptr, std::string("Missing renderer on ") + name);
    return *renderer;
}

void CheckWeights(IScene& scene, float first, float second) {
    auto& a = Renderer(scene, "First");
    auto& b = Renderer(scene, "Second");
    MorphHandle ah, bh;
    Check(a.ResolveMorph(Channel, ah) && b.ResolveMorph(Channel, bh), "Cannot resolve packaged morph channel");
    float value = 0;
    Check(a.ReadMorphWeight(ah, MorphSource::Evaluated, value) && Near(value, first), "Unexpected first weight");
    Check(!b.ReadMorphWeight(ah, MorphSource::Evaluated, value), "A handle crossed instances");
    Check(b.ReadMorphWeight(bh, MorphSource::Evaluated, value) && Near(value, second), "Weight leaked to second instance");
}

void CheckPlayback(IScene& scene, bool server);

MorphDriverSet Drivers(std::uint64_t animator) {
    MorphDriverSet set;
    set.AnimatorObjectID = animator;
    set.Parameters.push_back({OffsetID, -1});
    auto& driver = set.Drivers.emplace_back();
    driver.Output = Correction;
    driver.Input = {MorphDriverSource::Channel, Channel};
    driver.Steps.push_back({MorphDriverOp::Add, {MorphDriverSource::Parameter, OffsetID}});
    driver.Steps.push_back({MorphDriverOp::Add, {MorphDriverSource::JointAngle, 0, 0, "/joint"}});
    return set;
}

void BindSurfaceAndDriver(IGRuntime& runtime, IScene& scene, std::uint64_t animator) {
    std::string error;
    auto& source = Renderer(scene, "First");
    auto& target = Renderer(scene, "Second");
    auto drivers = Drivers(animator);
    Check(source.SetMorphDrivers(&drivers, error), error);
    MeshRenderData mesh;
    Check(runtime.GetResourceProvider()->LoadMesh(Mesh, mesh, error), error);
    const std::array weights{1.f, 0.f, 1.f, .5f};
    const std::array triangles{1u}; // vertex 2 is off this face, so the stored offset matters
    SurfaceBinding binding{source.GetGameObject()->GetInstanceID()};
    Check(BuildSurfaceBinding(mesh, mesh, {weights, triangles}, binding.Data, error), error);
    Check(target.SetSurfaceBinding(&binding, error), error);
}

void CheckBinding(IScene& scene, std::uint64_t animator) {
    auto& source = Renderer(scene, "First");
    auto& target = Renderer(scene, "Second");
    const auto layout = source.GetMorphLayout();
    const auto adjust = std::ranges::find(layout, Correction, &MorphChannelInfo::ID);
    Check(adjust != layout.end() && adjust->Mode == MorphEvaluationMode::LinearExtrapolation &&
        Near(adjust->MinWeight, -1) && Near(adjust->MaxWeight, 2), "Runtime layout lost channel limits or mode");
    const auto* drivers = source.GetMorphDrivers();
    Check(drivers && *drivers == Drivers(animator) && !target.GetMorphDrivers(),
        "Driver definition or Animator identity changed on load");
    const auto* binding = target.GetSurfaceBinding();
    Check(binding && binding->SourceObjectID == source.GetGameObject()->GetInstanceID() &&
        binding->Data && binding->Data->Points.size() == 4 && Near(binding->Data->Points[1].Weight, 0) &&
        binding->Data->Points[2].Triangle == 1 && std::abs(binding->Data->Points[2].Offset.Z) > 1 &&
        Near(binding->Data->Points[3].Weight, .5) && !source.GetSurfaceBinding(),
        "Surface binding lost its source instance or per-vertex weights");
}

void CheckCorrection(IScene& scene, float expected) {
    auto& source = Renderer(scene, "First");
    auto& target = Renderer(scene, "Second");
    MorphHandle a, b;
    float value = 0;
    Check(source.ResolveMorph(Correction, a) && target.ResolveMorph(Correction, b) &&
        source.ReadMorphWeight(a, MorphSource::Evaluated, value) && Near(value, expected),
        "Incorrect packaged driver result, expected " + std::to_string(expected));
    Check(target.ReadMorphWeight(b, MorphSource::Evaluated, value) && Near(value, 0),
        "Surface follower inherited the source's driver state");
}

void AddDisplayDefaults(IScene& scene) {
    auto* display = scene.CreateGameObject("Display");
    auto* mesh = display ? display->AddComponent<IMeshComponent>() : nullptr;
    Check(mesh != nullptr, "Cannot create display mesh");
    mesh->SetMesh(DisplayMesh);
    auto* renderer = display->AddComponent<IMeshRendererComponent>();
    Check(renderer && renderer->SetMaterials({DisplayMaterial}), "Cannot set display material reference");
    RendererDefaults defaults;
    defaults.Weights.push_back({Channel, .25f});
    defaults.Materials.push_back({0, "BaseColorTexture", DisplayTexture});
    Check(renderer->SetAppearanceDefaults(defaults), "Author defaults required a display resource");
}

Json::Value AuthorScene(IGRuntime& runtime, bool server) {
    std::string error;
    IScene* scene = nullptr;
    SceneDocument::ObjectIDs ids;
    Check(SceneDocument::Instantiate(SceneDocument::CreateDefault("Authoring"), runtime, scene, ids, error), error);
    auto* root = scene->CreateGameObject("Root");
    Check(root != nullptr, "Cannot create rig root");
    auto* joint = scene->CreateGameObject("Joint", root);
    auto* animator = root->AddComponent<IAnimatorComponent>();
    Check(joint && animator, "Cannot create test skeleton");
    animator->SetSkeleton(Skeleton);
    animator->SetDefaultClip(Clip);
    animator->SetPlayOnStart(false);
    if (!animator->SetNodeBindings({{"/joint", joint->GetInstanceID()}})) throw std::runtime_error(animator->GetLastError());
    if (server) {
        // Preserve authored references even when the package builder omits
        // display-only payloads. A bound logical joint still requires the rig.
        AddDisplayDefaults(*scene);
        JointAdjustment adjustment;
        adjustment.PositionOffset.Y = .25f;
        if (!animator->ResolveBoneHandle("/joint", adjustment.Bone) ||
            !animator->ApplyJointAdjustments(std::array{adjustment})) throw std::runtime_error(animator->GetLastError());
        auto* object = scene->CreateGameObject("Collision");
        auto* collider = object ? object->AddComponent<IMeshColliderComponent>() : nullptr;
        Check(collider && collider->SetShape({Mesh, false}), "Cannot assign packaged collision");
    }
    // Explicit CPU evaluation needs the same mesh channels in both hosts.
    // Store the follower before its source to exercise forward file references.
    for (const char* name : {"Second", "First"}) {
        auto* object = scene->CreateGameObject(name);
        auto* mesh = object ? object->AddComponent<IMeshComponent>() : nullptr;
        Check(mesh != nullptr, "Cannot create shared mesh component");
        mesh->SetMesh(Mesh);
        Check(object->AddComponent<IMeshRendererComponent>() != nullptr, "Cannot add mesh renderer");
    }
    auto& first = Renderer(*scene, "First");
    RendererDefaults defaults;
    defaults.Weights.push_back({Channel, .35f});
    if (!first.SetAppearanceDefaults(defaults)) throw std::runtime_error(first.GetAppearanceError());
    const MorphBinding binding{"LiftTarget", Channel, first.GetGameObject()->GetInstanceID(), Channel};
    if (!animator->SetMorphBindings(std::array{binding})) throw std::runtime_error(animator->GetLastError());
    BindSurfaceAndDriver(runtime, *scene, root->GetInstanceID());
    CheckPlayback(*scene, server);
    if (!first.SetMorphWeight(Channel, .1f, MorphLayer::LiveDelta)) throw std::runtime_error(first.GetAppearanceError());
    CheckWeights(*scene, .45f, .125f);
    // Neither the live delta nor the driver parameter override belongs in the file.
    Json::Value document;
    Check(SceneDocument::Serialize(*scene, ids, document, error), error);
    return document;
}

void CheckPlayback(IScene& scene, bool server) {
    std::string error;
    auto* root = scene.FindChild("Root");
    auto* joint = root ? root->FindChild("Joint") : nullptr;
    auto* animator = root ? root->GetComponent<IAnimatorComponent>() : nullptr;
    Check(joint && animator, "Packaged rig incomplete");
    CheckWeights(scene, .35f, .125f);
    auto& first = Renderer(scene, "First");
    CheckBinding(scene, root->GetInstanceID());
    Check(first.EvaluateMorphDrivers(error), error);
    CheckCorrection(scene, -.65f); // .35 + authored offset (-1) + identity joint angle
    if (!first.SetMorphWeight(Channel, -.05f, MorphLayer::LiveDelta)) throw std::runtime_error(first.GetAppearanceError());
    CheckWeights(scene, .30f, .125f);
    if (!animator->PlayClip(Clip, .5f, 1, false)) throw std::runtime_error(animator->GetLastError());
    std::uint64_t bound = 0;
    Check(animator->ResolveBone("/joint", bound) && bound == joint->GetInstanceID() &&
        Near(joint->GetTransform()->GetWorldMatrix()(0,3), 2), "Packaged rig lost joint binding or pose");
    if (server) {
        Check(animator->GetJointAdjustments().size() == 1 && Near(joint->GetTransform()->GetWorldMatrix()(1,3), .25),
            "Server lost the authored joint adjustment");
    }
    CheckWeights(scene, .50f, .125f); // .35 + (.30 - .10) - .05
    Check(first.EvaluateMorphDrivers(error), error);
    CheckCorrection(scene, -.45f); // reads the animated base before LiveDelta
    animator->StopClip();
    CheckWeights(scene, .30f, .125f);
    Check(first.ClearMorphWeights(MorphLayer::LiveDelta), "Cannot clear live layer");
    CheckWeights(scene, .35f, .125f);
    Check(first.SetMorphDriverParameter(OffsetID, 1), "Cannot override packaged driver parameter");
    Check(first.EvaluateMorphDrivers(error), error);
    CheckCorrection(scene, 1.35f);
}

void CheckCollision(IGRuntime& runtime, IScene& scene, GPlayer::Package& package, const CookedMeshCollisionData& cooked) {
    std::string error;
    Bytes restored;
    Check(package.LoadMeshCollision(Mesh, false, restored, error) && restored == cooked.Triangle,
        "Triangle bytes shifted by morph payload");
    Check(package.LoadMeshCollision(Mesh, true, restored, error) && restored == cooked.Convex,
        "Convex bytes shifted by morph payload");
    PhysicsRaycastHit hit;
    auto* object = scene.FindChild("Collision");
    Check(object && runtime.Raycast(&scene, {{0,8,-.25},{0,-1,0}}, 20, hit, {}, error), error);
    Check(hit.Collider.ObjectID == object->GetInstanceID() && Near(hit.Position.Y, 1.5), "Incorrect server collision query");
}

void CheckPrunedDisplay(IScene& scene, IRuntimeResourceProvider& package) {
    Check(package.IsMissing(DisplayMesh) && package.IsMissing(DisplayMaterial) && package.IsMissing(DisplayTexture),
        "Display-only resources leaked into the logic package");
    auto& renderer = Renderer(scene, "Display");
    const auto defaults = renderer.GetAppearanceDefaults();
    Check(defaults.Weights.size() == 1 && defaults.Weights.front() == MorphWeight{Channel, .25f} &&
        defaults.Materials.size() == 1 && defaults.Materials.front().Name == "BaseColorTexture" &&
        std::get<ResourceReference>(defaults.Materials.front().Value) == DisplayTexture,
        "Server failed to preserve unresolved author defaults");
}

void CheckRejectedScene(const char* sdk, GPlayer::Package& package, const char* field) {
    std::string error;
    std::unique_ptr<IGRuntime> runtime(Export(sdk));
    Check(runtime != nullptr, "Cannot load cold Runtime SDK");
    const auto role = package.Headless() ? ScriptExecutionDomain::Server : ScriptExecutionDomain::Client;
    Check(runtime->SetScriptExecutionDomain(role, error), error);
    runtime->SetResourceProvider(&package);
    Check(package.LoadProjectSettings(*runtime, error), error);
    IScene* scene = nullptr;
    const auto count = runtime->GetSceneCount();
    const bool loaded = package.LoadFirstScene(*runtime, scene, error);
    Check(!loaded && !scene && runtime->GetSceneCount() == count && error.find(field) != std::string::npos,
        std::string("Expected scene rollback for ") + field + ": " + error);
}

void CheckRequiredResource(const char* sdk, GPlayer::Package& package, const fs::path& directory, bool server) {
    // Probe direct cold loads before any join batch makes these bytes resident.
    const auto& ref = server ? Skeleton : Mesh;
    const auto file = directory / "Artifact" / PreparedResources::ArtifactFilename(ref.Guid, ref.LocalID);
    fs::rename(file, directory / "Missing");
    CheckRejectedScene(sdk, package, server ? "JointAdjustments" : "MorphBindings");
    if (!server) {
        // A valid mesh of the same byte size and identity can still invalidate
        // the recorded surface. Change one rest position, keeping every range.
        fs::copy_file(directory / "Missing", file);
        const float x = -.75f;
        std::fstream changed(file, std::ios::in | std::ios::out | std::ios::binary);
        changed.write(reinterpret_cast<const char*>(&x), sizeof x);
        changed.close();
        Check(changed.good(), "Cannot stage mismatched surface geometry");
        CheckRejectedScene(sdk, package, "Surface");
        fs::remove(file);
    }
    fs::rename(directory / "Missing", file);
}

void CheckRoundTrip(const char* sdk, bool server) {
    Directory directory;
    GPlayer::Package package;
    std::optional<Assets> inputs;
    std::string error;
    std::unique_ptr<IGRuntime> author(Export(sdk));
    Check(author != nullptr, "Cannot load authoring Runtime SDK");
    const auto cooker = server ? author->GetMeshCollisionCooker() : MeshCollisionCooker{};
    Check(!server || (cooker.Cook && cooker.Format), "Cannot cook collision for current physics backend");
    auto& source = inputs.emplace(false, cooker);
    author->SetResourceProvider(&source);
    source.Save(directory.Path, AuthorScene(*author, server), server, author->GetProjectSettings());
    Check(!source.DisplayReads, "Author defaults eagerly fetched display assets");
    author.reset();

    Check(package.Open(directory.Path, error), error);
    Check(package.Headless() == server && package.HasGameLogic() == server, "Package role mismatch");
    CheckRequiredResource(sdk, package, directory.Path, server);
    std::unique_ptr<IGRuntime> runtime(Export(sdk));
    Check(runtime != nullptr, "Cannot load packaged Runtime SDK");
    Check(runtime->SetScriptExecutionDomain(server ? ScriptExecutionDomain::Server : ScriptExecutionDomain::Client, error), error);
    runtime->SetResourceProvider(&package);
    runtime->SetInputEnabled(false);
    Check(package.LoadProjectSettings(*runtime, error), error);
    if (!server) InstallJoin(package, directory.Path);
    // Force fresh instance identities; a serialized live Animator target must fail this test.
    auto* other = runtime->CreateScene("Unrelated");
    Check(other && other->CreateGameObject("Unrelated"), "Cannot shift runtime object identities");
    Check(runtime->DestroyScene(other), "Cannot release initial scene");
    IScene* scene = nullptr;
    Check(package.LoadFirstScene(*runtime, scene, error) && scene, error);
    scene->SetSimulationEnabled(true);
    Check(runtime->BeginExecution(error), error);
    CheckPlayback(*scene, server);
    if (server) {
        CheckPrunedDisplay(*scene, package);
        CheckCollision(*runtime, *scene, package, source.Collision);
    }
    const float step = 1.f / runtime->GetProjectSettings().SimulationHz;
    Check(Renderer(*scene, "First").SetMorphDriverParameter(OffsetID, -.75f), "Cannot queue driver update");
    runtime->AdvanceFrame(step, 1, step, 0);
    CheckCorrection(*scene, -.40f); // no explicit refresh at run time
    runtime->CompleteInputFrame();
    Check(runtime->EndFrame(error) && runtime->EndExecution(error), error);
#if defined(_WIN32) && !defined(GRUNTIME_STATIC_LINK)
    Check(!GetModuleHandleW(L"GRHI.dll"), "A logic-only package test loaded the graphics backend");
#endif
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--assets") {
            CheckCatalog(false);
            CheckCatalog(true);
        }
        else if (argc == 3 && std::string_view(argv[2]) == "Deformation") CheckRoundTrip(argv[1], false);
        else if (argc == 3 && std::string_view(argv[2]) == "ServerLogic") CheckRoundTrip(argv[1], true);
        else return 2;
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}

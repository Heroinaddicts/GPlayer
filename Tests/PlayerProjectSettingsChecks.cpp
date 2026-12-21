#include "PlayerPackage.h"
#include "GRuntimeExport.h"
#include "PreparedProjectSettings.h"
#include "PlayerFixture.h"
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
}

int main() {
    try {
        TemporaryPackage fixture;
        WriteStartupScene(fixture.Directory);
        GPlayer::Package package;
        std::string error;
        Check(package.Open(fixture.Directory, error), error);
        std::unique_ptr<GRuntime::IGRuntime> runtime(Export(RUNTIME_LIBRARY_DIRECTORY));
        Check(runtime != nullptr, "Cannot load the matching Runtime SDK");
        runtime->SetResourceProvider(&package);
        Check(runtime->GetProjectSettings().AntiAliasing == Mode::Off, "Runtime default must be Off");
        Check(runtime->GetProjectSettings().PhysicsBackend == DefaultBackend, "Runtime platform default mismatch");
        const auto defaultName = ProjectSettingsFormat::PhysicsBackendName(DefaultBackend);
        const auto path = fixture.Directory / "ProjectSettings.json";
        GRuntime::RuntimeProjectSettings settings;
        settings.Tags.push_back({1, "Player"});
        settings.NextTagID = 2;
        for (const auto& [mode, name] : {std::pair{Mode::SSAA2x, "SSAA2x"},
                 std::pair{Mode::Off, "Off"}, std::pair{Mode::SSAA4x, "SSAA4x"}}) {
            settings.AntiAliasing = mode;
            const auto encoded = ProjectSettingsFormat::EncodeDocument(settings);
            Check(encoded["Version"].asUInt() == 3 && encoded["AntiAliasing"] == name &&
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
        document["Version"] = 4;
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

#include "PlayerPackage.h"
#include "GRuntimeExport.h"
#include "PreparedProjectSettings.h"
#include "PlayerFixture.h"
#include <fstream>
#include <iostream>
#include <memory>
#include <random>
#include <stdexcept>
#include <utility>

namespace {
namespace fs = std::filesystem;
using Mode = GRuntime::AntiAliasingMode;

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
        const auto path = fixture.Directory / "ProjectSettings.json";
        GRuntime::RuntimeProjectSettings settings;
        settings.Tags.push_back({1, "Player"});
        settings.NextTagID = 2;
        for (const auto& [mode, name] : {std::pair{Mode::SSAA2x, "SSAA2x"},
                 std::pair{Mode::Off, "Off"}, std::pair{Mode::SSAA4x, "SSAA4x"}}) {
            settings.AntiAliasing = mode;
            const auto encoded = ProjectSettingsFormat::EncodeDocument(settings);
            Check(encoded["Version"].asUInt() == 2 && encoded["AntiAliasing"] == name,
                "Unexpected packaged anti-aliasing format");
            Write(path, PreparedResources::JsonText(encoded));
            Check(package.LoadProjectSettings(*runtime, error), error);
            Check(runtime->GetProjectSettings() == settings, "Packaged settings differ from Runtime settings");
            std::cout << "Loaded " << name << '\n';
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
        auto document = ProjectSettingsFormat::EncodeDocument(settings);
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

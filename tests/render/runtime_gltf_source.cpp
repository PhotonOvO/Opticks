#include "../../src/loader/GltfSource.h"

#include <filesystem>
#include <iostream>
#include <chrono>
#include <fstream>
#include "../../src/loader/TextureSidecar.h"

int main(int argc, char** argv)
{
    using namespace demo::gltf;
    if (argc != 2)
        return 1;

    const std::filesystem::path path(argv[1]);
    ValidatedGltfSource source;
    if (auto failure = GltfSourceReader::readValidated(path, source))
    {
        std::cerr << failure->message << '\n';
        return 2;
    }
    if (!source.model || !source.validation.valid() || source.format != GltfDocumentFormat::ascii ||
        !source.dependencies.empty() || !std::filesystem::equivalent(path, source.path))
        return 3;

    const auto* original = source.model.get();
    GltfLoadOptions options;
    options.limits.maxSourceBytes = 1;
    const auto error = GltfSourceReader::readValidated(path, source, options);
    if (!error || error->code != GltfLoadError::sourceTooLarge || source.model.get() != original)
        return 4;

    options = {};
    options.limits.maxNodes = 0;
    const auto rejected = GltfSourceReader::readValidated(path, source, options);
    if (!rejected || rejected->code != GltfLoadError::validationFailed ||
        rejected->validation.valid() || source.model.get() != original)
        return 5;
    const auto folder = std::filesystem::temp_directory_path() /
        ("mgif-images-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!std::filesystem::create_directory(folder)) return 6;
    const auto manifest = folder / "scene.gltf";
    std::ofstream(manifest) << R"({"asset":{"version":"2.0"},"images":[{"uri":"base%20color.png"}]})";
    std::ofstream(folder / "base color.png") << "original";
    const auto selected = [&](const std::string& expected) {
        ValidatedGltfSource parsed;
        if (auto failure = GltfSourceReader::readValidated(manifest, parsed)) {
            std::cerr << failure->message << '\n';
            return false;
        }
        return parsed.dependencies.size() == 1 &&
               parsed.dependencies.front().resolvedPath.filename() == expected;
    };
    bool ok = selected("base color.png");
    // The source reader preserves opaque bytes. The GPU upload validates KTX2.
    std::ofstream(folder / "base color.ktx2") << "desktop";
    std::ofstream(folder / "base color.mobile.ktx2") << "mobile";
    ok = selected(std::string("base color") + demo::textureSidecarSuffix()) && ok;
    for (const auto& name : {"scene.gltf", "base color.png", "base color.ktx2", "base color.mobile.ktx2"})
        std::filesystem::remove(folder / name);
    std::filesystem::remove(folder);
    return ok ? 0 : 7;
}

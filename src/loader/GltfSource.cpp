#include "GltfLoader.h"
#include "SceneCacheSerializer.h"
#include "../core/logger.h"
#include "GltfSource.h"
#include <tiny_gltf.h>
#include <utility>
#include <cstdlib>
#include <unordered_set>

namespace demo {
bool GltfLoader::load(const std::string& filepath, GltfModel& outModel) {
    GltfModel candidate;
    if(!loadCandidate(filepath, candidate)) {
        return false;
    }
    outModel = std::move(candidate);
    return true;
}


bool GltfLoader::loadCandidate(const std::string& filepath, GltfModel& outModel)
{
    gltf::ValidatedGltfSource source;
    if(auto failure = gltf::GltfSourceReader::readValidated(std::filesystem::path(filepath), source))
    {
        m_lastError = failure->message.empty() ? "Failed to load glTF" : failure->message;
        return false;
    }
    const auto dependencies = gltf::dependencyPaths(source.path, source.dependencies);
    return decodeSource(*source.model, source.path, std::nullopt, dependencies, true, outModel);
}

bool GltfLoader::decodeSource(const tinygltf::Model& model, const std::filesystem::path& sourcePath,
                              std::optional<int> selectedScene, std::span<const std::filesystem::path> dependencies,
                              bool cacheable, GltfModel& outModel)
{
    m_lastError.clear();
    // Cache keys identify a file, not the active scene in an editor session.
    const int fileScene = model.defaultScene < 0 && !model.scenes.empty() ? 0 : model.defaultScene;
    if(cacheable && !std::getenv("MGIP_DISABLE_SCENE_CACHE") && !sourcePath.empty() && (!selectedScene || *selectedScene == fileScene))
    {
        SceneCacheSerializer cache;
        const std::filesystem::path cachePath = cache.buildCachePath(sourcePath);
        GltfModel cached;
        // An added sidecar changes the selection without touching the old files.
        const auto matchesSelection = [&] {
            std::unordered_set<std::string> selected;
            for(const auto& path : dependencies)
                selected.insert(path.generic_string());
            if(selected.size() != cached.dependencies.size()) return false;
            for(const auto& item : cached.dependencies)
                if(!selected.contains(item.relativePath)) return false;
            return true;
        };
        if(cache.isCacheValid(cachePath, sourcePath) && cache.loadCache(cachePath, cached) && matchesSelection())
        {
            if(!describeSource(model, cached.metadata)) return false;
            outModel = std::move(cached);
            LOGI("[SceneCache] hit: loaded %s from %s", sourcePath.filename().string().c_str(),
                 cachePath.string().c_str());
            return true;
        }
        if(!decodeRuntime(model, sourcePath, selectedScene, dependencies, outModel))
        {
            return false;
        }
        if(cache.saveCache(cachePath, outModel, sourcePath))
        {
            LOGI("[SceneCache] miss: decoded %s and wrote cache %s",
                 sourcePath.filename().string().c_str(), cachePath.string().c_str());
        }
        else
        {
            LOGW("[SceneCache] decoded %s but failed to write cache: %s",
                 sourcePath.filename().string().c_str(), cache.getLastError().c_str());
        }
        return true;
    }
    return decodeRuntime(model, sourcePath, selectedScene, dependencies, outModel);
}
} // namespace demo

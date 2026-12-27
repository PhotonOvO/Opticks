#define SDL_MAIN_USE_CALLBACKS 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include "Probe.h"
#ifdef MGIP_GPU_SKINNING
#include "../../src/animation/AnimationPlayer.h"
#include <algorithm>
#endif
#include "../../src/render/gpu_scene/SceneCandidate.h"
#include "../../src/render/renderer/RendererFactory.h"
#include "../../src/render/view/SceneViewResolver.h"
#include "../../src/scene/SceneAssetBuilder.h"
#include "../../src/scene/geometry/MeshLodBuilder.h"
#include "../../src/rhi/metal/MetalSurface.h"
#include "../../src/rhi/RHICommandBuffer.h"
#include "../../src/rhi/metal/MetalPresentationObserver.h"
#include <glm/gtc/matrix_transform.hpp>
#include <array>
#include <chrono>
#include <charconv>
#include <vector>
#include <cmath>
#include <deque>
#include <map>
#ifdef HMOBILE_CINEMATIC
#include <meshoptimizer.h>
#include "../../src/scene/geometry/MeshletConverter.h"
#endif
#include <cstring>
#include <fstream>
#include <future>
#include <filesystem>
#include <iomanip>
#include <stdexcept>
#include <string_view>

namespace
{
using namespace demo;
using Clock = std::chrono::steady_clock;

// The glTF loader expands every node occurrence. Retain each occurrence and its
// transform, but upload one mesh and build one BLAS per identical static primitive.
void shareStaticGeometry(SceneAsset& scene)
{
    if (!scene.meshletPayloads.empty() || !scene.meshLodPayloads.empty()) return;
    std::map<std::pair<uint32_t,uint32_t>, uint32_t> first;
    std::vector<uint32_t> remap;
    std::vector<SceneMesh> unique;
    for (const auto& m : scene.meshes)
    {
        const uint32_t index = uint32_t(unique.size());
        const auto key = std::make_pair(m.sourceMeshIndex, m.sourcePrimitiveIndex);
        if (!m.skinned && !m.dynamicShadowCaster)
        {
            auto [it, added] = first.emplace(key, index);
            if (!added)
            {
                const auto& other = unique[it->second];
                if (m.materialIndex == other.materialIndex && m.vertexCount == other.vertexCount &&
                    m.indexCount == other.indexCount && m.localVisible == other.localVisible &&
                    m.effectiveVisible == other.effectiveVisible &&
                    !std::memcmp(scene.vertexPayload.data()+m.vertexOffset,
                                 scene.vertexPayload.data()+other.vertexOffset, size_t(m.vertexCount)*48) &&
                    !std::memcmp(scene.indexPayload.data()+m.indexOffset,
                                 scene.indexPayload.data()+other.indexOffset, size_t(m.indexCount)*sizeof(uint32_t)))
                {
                    remap.push_back(it->second);
                    continue;
                }
            }
        }
        unique.push_back(m);
        remap.push_back(index);
    }
    for (auto& node : scene.nodes)
        for (auto& mesh : node.meshRefs) mesh = remap.at(mesh);
    for (auto& primitive : scene.primitives) primitive.meshIndex = remap.at(primitive.meshIndex);
    SDL_Log("Bistro meshes: %zu occurrences, %zu unique", scene.meshes.size(), unique.size());
    scene.meshes = std::move(unique);
}

#ifdef HMOBILE_CINEMATIC
// Keep the original vertices and triangles, including winding. Reuse
// transformed vertices across nearby triangles in opaque static draws.
void improveStaticLocality(SceneAsset& scene)
{
    if (!scene.meshletPayloads.empty() || !scene.meshLodPayloads.empty()) return;
    constexpr size_t stride = 48;
    std::vector<uint8_t> vertices, indices;
    std::vector<uint32_t> order;
    for (auto& mesh : scene.meshes)
    {
        const auto* src = scene.vertexPayload.data() + mesh.vertexOffset;
        const auto* idx = scene.indexPayload.data() + mesh.indexOffset;
        mesh.vertexOffset = uint32_t(vertices.size());
        mesh.indexOffset = uint32_t(indices.size());
        if (!mesh.skinned && !mesh.dynamicShadowCaster && mesh.alphaMode == 0 &&
            mesh.indexCount >= 192 && mesh.indexCount % 3 == 0)
        {
            order.resize(mesh.indexCount);
            std::memcpy(order.data(), idx, order.size() * sizeof(uint32_t));
            meshopt_optimizeVertexCache(order.data(), order.data(), order.size(), mesh.vertexCount);
            vertices.resize(vertices.size() + stride * mesh.vertexCount);
            mesh.vertexCount = uint32_t(meshopt_optimizeVertexFetch(vertices.data()+mesh.vertexOffset,
                order.data(), order.size(), src, mesh.vertexCount, stride));
            vertices.resize(mesh.vertexOffset + stride * mesh.vertexCount);
            idx = reinterpret_cast<const uint8_t*>(order.data());
        }
        else
            vertices.insert(vertices.end(), src, src + stride * mesh.vertexCount);
        indices.insert(indices.end(), idx, idx + sizeof(uint32_t) * mesh.indexCount);
    }
    scene.vertexPayload = std::move(vertices);
    scene.indexPayload = std::move(indices);
}

// Build the indexed meshlet stream only after vertex remapping and instance
// sharing. The actor and blended draws retain their original index order.
void buildMobileMeshlets(SceneAsset& scene)
{
    constexpr size_t stride = 48;
    scene.meshletPayloads.resize(scene.meshes.size());
    size_t split = 0, clusters = 0;
    for (size_t i = 0; i < scene.meshes.size(); ++i)
    {
        const auto& mesh = scene.meshes[i];
        auto& dst = scene.meshletPayloads[i];
        if (!mesh.indexCount || !mesh.vertexCount) continue;
        const auto* vertices = scene.vertexPayload.data() + mesh.vertexOffset;
        GltfMeshData source;
        source.indices.resize(mesh.indexCount);
        std::memcpy(source.indices.data(), scene.indexPayload.data() + mesh.indexOffset,
                    size_t(mesh.indexCount) * sizeof(uint32_t));
        MeshletConversionResult result;
        // Asset units vary between the town and the grove. Split only large,
        // dense draws to keep the indexed command count bounded on mobile.
        const auto span = mesh.localBoundsMax - mesh.localBoundsMin;
        const auto worldSpan = glm::abs(glm::vec3(mesh.exportTransform[0])) * span.x
                             + glm::abs(glm::vec3(mesh.exportTransform[1])) * span.y
                             + glm::abs(glm::vec3(mesh.exportTransform[2])) * span.z;
        if (!mesh.skinned && !mesh.dynamicShadowCaster && mesh.alphaMode != 2 &&
            mesh.indexCount >= 36000 && glm::length(worldSpan) >= 12.f)
        {
            source.positions.resize(size_t(mesh.vertexCount) * 3);
            for (size_t j = 0; j < mesh.vertexCount; ++j)
                std::memcpy(source.positions.data()+j*3, vertices+j*stride, 3*sizeof(float));
            result = MeshletConverter::convert(source, 240, 256);
            ++split;
        }
        else
        {
            result.packedIndices = std::move(source.indices);
            SceneMeshlet single{};
            single.indexCount = mesh.indexCount;
            single.coneAxisCutoff = glm::vec4(0,0,0,1);
            result.meshlets.push_back(single);
        }
        if (result.packedIndices.size() != mesh.indexCount || result.meshlets.empty())
            throw std::runtime_error("Incomplete mobile meshlet conversion");

        for (auto& cluster : result.meshlets)
        {
            glm::vec3 lo(1.e30f), hi(-1.e30f);
            for (uint32_t j = 0; j < cluster.indexCount; ++j)
            {
                const auto v = result.packedIndices.at(size_t(cluster.indexOffset)+j);
                if (v >= mesh.vertexCount) throw std::runtime_error("Meshlet vertex out of range");
                glm::vec3 position;
                std::memcpy(&position, vertices+size_t(v)*stride, 3*sizeof(float));
                lo = glm::min(lo,position);
                hi = glm::max(hi,position);
            }
            const auto center = (lo+hi)*.5f;
            const auto extent = glm::max(hi-center,center-lo);
            const float radius = std::max(glm::length(extent), 1.e-6f);
            cluster.boundsSphere = glm::vec4(center, radius);
            // Bit 31 marks the optional half extents. Round outward to 10 bits
            // per axis, relative to the sphere radius. The GPU uses the live transform.
            const auto q = glm::uvec3(glm::ceil(glm::min(extent/radius,glm::vec3(1.f))*1023.f));
            const bool wind = (mesh.alphaMode == 0 && mesh.alphaCutoff == .40625f)
                           || (mesh.alphaMode == 1 &&
                               (mesh.alphaCutoff == .421875f || mesh.alphaCutoff == .453125f));
            cluster.padding = 0x80000000u | (wind ? 0x40000000u : 0u)
                            | q.x | (q.y << 10) | (q.z << 20);
        }
        clusters += result.meshlets.size();
        dst.meshletData.resize(result.meshlets.size()*sizeof(SceneMeshlet));
        dst.indexData.resize(result.packedIndices.size()*sizeof(uint32_t));
        std::memcpy(dst.meshletData.data(), result.meshlets.data(), dst.meshletData.size());
        std::memcpy(dst.indexData.data(), result.packedIndices.data(), dst.indexData.size());
    }
    SDL_Log("Mobile meshlets: %zu split meshes, %zu unique clusters", split, clusters);
}
#endif

// Optional geometry budget. Preserve the original vertex layout and lock mesh
// borders through MeshLodBuilder. Keep the animated actor at source resolution.
void compactStaticMeshes(SceneAsset& scene)
{
    constexpr size_t stride = 48;
    std::vector<uint8_t> vertices, indices;
    for (auto& mesh : scene.meshes)
    {
        const auto* source = scene.vertexPayload.data() + mesh.vertexOffset;
        const auto* triangles = reinterpret_cast<const uint32_t*>(scene.indexPayload.data()+mesh.indexOffset);
        MeshLodChain chain;
        if (!mesh.skinned && !mesh.dynamicShadowCaster)
            chain = MeshLodBuilder::build(reinterpret_cast<const float*>(source), mesh.vertexCount,
                                          stride, {true, true}, triangles, mesh.indexCount);
        if (!chain.levels.empty())
        {
            const auto& level = chain.levels.back();
            triangles = chain.indices.data() + level.indexOffset;
            mesh.indexCount = level.indexCount;
        }
        mesh.vertexOffset = uint32_t(vertices.size());
        mesh.indexOffset = uint32_t(indices.size());
        std::vector<uint32_t> remap(mesh.vertexCount, UINT32_MAX);
        uint32_t count = 0;
        indices.resize(indices.size() + sizeof(uint32_t)*mesh.indexCount);
        for (uint32_t i=0; i<mesh.indexCount; ++i)
        {
            const auto old = triangles[i];
            auto& index = remap.at(old);
            if (index == UINT32_MAX)
            {
                index = count++;
                const auto* v = source + stride*old;
                vertices.insert(vertices.end(), v, v+stride);
            }
            std::memcpy(indices.data()+mesh.indexOffset+i*sizeof(index), &index, sizeof(index));
        }
        mesh.vertexCount = count;
    }
    scene.vertexPayload = std::move(vertices);
    scene.indexPayload = std::move(indices);
}

struct Row
{
    std::shared_ptr<soak::Presentation> stamp = std::make_shared<soak::Presentation>();
    int thermal{}, tier{};
    double memory{}, peakMemory{}, metalMemory{}, cpu{}, gpu{}, tileGpu{}, ddgiGpu{}, depthGpu{}, pyramidGpu{}, cullGpu{};
    uint64_t serial{}, issued{}, profileFrame{};
    uint32_t profileSlot{};
    uint32_t renderWidth{}, renderHeight{}, displayWidth{}, displayHeight{};
    uint32_t builds{}, refits{};
    uint64_t bytes{};
    uint32_t probeBudget{};
    double reflectionGpu{}, finalGpu{}, exposure{}, animation{}, shadowGpu{};
    bool reflected{};
    bool hiz{}, multiBounce{}, probeTrace{}, resolved{}, animated{}, productionLighting{};
    const char* capture{};
};

thread_local Row* current{};
bool observe(void* drawable)
{
    if (current->capture)
        soak::saveTextures(drawable, rhi::metal::capturedUpscale, current->capture);
    soak::present(drawable, current->stamp);
    return true;
}

struct ObserveFrame
{
    explicit ObserveFrame(Row& row, bool meter)
    {
        current = &row;
        if (meter)
            rhi::metal::compositionObserver = [](void* cmd, void* image) {
                soak::encodeLuma(cmd, image, current->issued);
            };
        rhi::metal::capturePresentation = row.capture != nullptr;
        rhi::metal::presentObserver = observe;
    }
    ~ObserveFrame()
    {
        rhi::metal::presentObserver = nullptr;
        rhi::metal::capturePresentation = false;
        rhi::metal::capturedUpscale = nullptr;
        rhi::metal::compositionObserver = nullptr;
        current = nullptr;
    }
};

struct Run
{
    SDL_Window* window{};
    SceneUploadResult binding;
    std::unique_ptr<rhi::Surface> surface;
#ifdef HMOBILE_CINEMATIC
    static constexpr bool cinematic = true;
#else
    static constexpr bool cinematic = false;
#endif
    RendererCreateResult session = RendererFactory::create(RendererType::hmobile,
        rhi::BackendType::metal, {.gtao=false, .ssr=false, .bloom=cinematic, .history=true});
    SceneAsset asset;
    glm::vec3 origin{};
    uint64_t rtRevision{}, startupBuilds{};
    unsigned undisplayed{}, dropped{}, consecutiveDrops{};
    glm::vec3 center{};
    // tools/android/bake_camera.py writes 120 seconds of XYZ, yaw and pitch.
    using CameraPose = std::array<float, 5>;
    static constexpr unsigned trackHz = 60;
    std::vector<CameraPose> track;
    bool hasTrack{}, useMeshlets{}, compactScene{}, opaqueHiZ{};
#ifdef MGIP_GPU_SKINNING
    std::unique_ptr<animation::AnimationPlayer> actor;
    glm::mat4 actorWorld{1.f};
    shaderio::SkinningUniforms skinning{};
    unsigned poseCount{};
#ifdef HMOBILE_CINEMATIC
    std::vector<float> bindVertices, posedVertices;
    struct Influence
    {
        glm::vec4 weights;
        std::array<uint8_t,4> joints;
    };
    std::vector<Influence> influences;

    void prepareInfluences()
    {
        // The GLTF payload packs joint and weight into the same float.
        // They are immutable even though the joint matrices change every frame.
        influences.resize(bindVertices.size()/12);
        for (size_t i = 0; i < influences.size(); ++i)
        {
            const float* v = &bindVertices[i*12];
            const glm::vec4 lanes(v[8], v[9], v[10], -v[11]-2.f);
            auto& inf = influences[i];
            inf.weights = glm::fract(lanes);
            inf.weights /= std::max(glm::dot(inf.weights, glm::vec4(1.f)), 1.e-6f);
            for (int j = 0; j < 4; ++j)
            {
                if (!(lanes[j]>=0 && lanes[j]<65)) throw std::runtime_error("Invalid actor influence");
                inf.joints[j] = uint8_t(lanes[j]);
            }
        }
    }

    void poseRayMesh()
    {
        // Match skin_vertex.h, retaining local coordinates for the TLAS instance.
        for(size_t i=0;i<bindVertices.size();i+=12)
        {
            const float* v=bindVertices.data()+i;
            const auto& inf = influences[i/12];
            glm::mat4 skin(0.f);
            for (int j = 0; j < 4; ++j)
                skin += skinning.skinPalette[inf.joints[j]] * inf.weights[j];
            const glm::vec3 p=skin*glm::vec4(v[0],v[1],v[2],1);
            const glm::vec3 n=glm::normalize(glm::mat3(skin)*glm::vec3(v[3],v[4],v[5]));
            std::memcpy(posedVertices.data()+i,&p,12);
            std::memcpy(posedVertices.data()+i+3,&n,12);
        }
    }
#endif
    bool actorView{};
#endif
    float radius{};
    static constexpr int width = 1920, height = 1080;
    rhi::metal::MetalSurface* metalSurface{};
    int thermal{};
    double memory{}, peakMemory{}, metalMemory{}, first{}, last{}, windowStart{}, gpuSum{};
    unsigned frames{}, samples{};
    uint64_t serial{};
    HMobilePerformance policy;
    std::deque<Row> pending;
    std::ofstream csv, luma, overview;
    bool meter{};
    Clock::time_point start, previous;
    std::future<RuntimeSceneCandidate> loading;
    unsigned lightingSamples{};
    int stillSecond{-1};
    unsigned reflectionMode=1;
    float actorTimeOffset=0;
    bool reflectionView{};
    float exposure=1.5f, exposureSample{};
    bool preview{};
    bool shortRun{true}, finished{}, compare{}, tileProfile{}, tileSplit{}, tileHeavy{}, hold25{}, diagnosticLighting{};
    unsigned presented{}, encoded{};
    uint64_t issuedFrames{};
    // Initialize the irradiance grid and exposure before the camera starts.
    uint32_t leadIn{};
    double playbackStart{}, animationTime{};
    uint64_t lastPresentedIndex{};
    bool nativeQuality{};
    int clipSecond{-1};
    int tourOffset{};
    float previousWindTime{};
    bool hasGrove{}, fullShadow{};
    std::vector<GrassTile> grassTiles;
    std::vector<GrassTile> grassWindow;
    glm::vec3 grassAnchor{};
    bool grassWindowValid{};

    std::span<const GrassTile> nearbyGrass(const glm::vec3& eye)
    {
        // grass.bin is immutable for the duration of this run. Keep the input
        // order for depth ties and include every tile the exact per-frame
        // test could accept anywhere within eight metres of the anchor.
        const auto step = eye - grassAnchor;
        if (!grassWindowValid || glm::dot(step,step) >= 64.f)
        {
            grassWindow.clear();
            for (const auto& tile : grassTiles)
            {
                const auto delta = glm::vec3(tile.x+.5f,tile.centerY,tile.z+.5f) - eye;
                const float guard = 35.f + tile.radius + 8.01f;
                if (glm::dot(delta,delta) <= guard*guard) grassWindow.push_back(tile);
            }
            grassAnchor = eye;
            grassWindowValid = true;
        }
        return grassWindow;
    }
    std::vector<glm::vec4> staticOccluders;
    bool disableOccluders{};
    bool burst{}, freeze{};
    std::string clipName;
    bool showPasses{true}, fixedQuality{}, balanced{}, fixed720{};
    double hudStart{}, hudCpuMs{}, hudPeakMs{};
    unsigned hudFrames{}, hudUpdates{};
    unsigned comparisonFrame{};
    bool metalFX=HMOBILE_METALFX, dynamic=HMOBILE_DYNAMIC;
    float ceiling=HMOBILE_SCALE;

    ~Run()
    {
        if (loading.valid()) loading.wait();
        if (session && session.renderer->support().initialized) session.renderer->shutdown();
        surface.reset();
        if (window) SDL_DestroyWindow(window);
        soak::keepAwake(false);
    }

    void init(int argc, char** argv)
    {
        bool timedRun = false;
        bool objectCulling = false;
        for (int i=1; i<argc; ++i)
        {
            const std::string_view arg(argv[i]);
#ifdef MGIP_GPU_SKINNING
            if (arg=="--actor-view") actorView=true;
#endif
            if (arg=="--reflection-view") reflectionView=true;
            if (arg=="--next-pose") actorTimeOffset=.85f;
            if (arg=="--probe-only") reflectionMode=0;
            if (arg=="--reflection-hits") reflectionMode=2;
            if (arg=="--full-shadow") fullShadow=true;
            if (arg=="--burst") burst=true;
            if (arg=="--freeze") freeze=true;
            if (arg=="--still-opening") stillSecond=0;
            if (arg=="--still-25") stillSecond=25;
            if (arg=="--tile-profile") tileProfile=true;
            if (arg=="--diagnostic-lighting") diagnosticLighting=true;
            if (arg=="--hold-25") hold25=true;
            if (arg=="--tile-heavy") tileProfile=tileSplit=tileHeavy=true;
            if (arg=="--tile-split") tileProfile=tileSplit=true;
            if (arg=="--compact-scene") compactScene=true;
            if (arg=="--no-occluders") disableOccluders=true;
            if (arg=="--opaque-hiz") opaqueHiZ=true;
            if (arg=="--meshlets") useMeshlets=true;
            if (arg=="--object-culling") objectCulling=true;
            if (arg=="--lighting") compare=true;
            if (arg=="--clip-opening" || arg=="--clip-25")
            {
                if (clipSecond >= 0) throw std::runtime_error("Choose one clip");
                clipSecond = arg=="--clip-opening" ? 0 : 25;
            }
            if (arg.starts_with("--tour-at="))
            {
                const auto seconds=arg.substr(10);
                const auto end=seconds.data()+seconds.size();
                const auto parsed=std::from_chars(seconds.data(),end,tourOffset);
                if (parsed.ec!=std::errc{} || parsed.ptr!=end || tourOffset<0 || tourOffset>=3600)
                    throw std::runtime_error("Expected --tour-at=<whole seconds>");
            }
            if (arg.starts_with("--clip-at="))
            {
                const auto value = arg.substr(10);
                const auto end = value.data()+value.size();
                if (clipSecond >= 0) throw std::runtime_error("Choose one clip");
                const auto parsed = std::from_chars(value.data(), end, clipSecond);
                if (parsed.ec!=std::errc{} || parsed.ptr!=end || clipSecond<0 || clipSecond>=3600)
                    throw std::runtime_error("Expected --clip-at=<whole seconds>");
            }
            if (arg=="--short" || arg=="--soak") timedRun = true;
            if (arg=="--soak") shortRun=false;
            if (arg=="--meter") meter=true;
            if (arg=="--no-hud") showPasses=false;
            if (arg=="--short") shortRun=true;
            if (arg=="--quality") { fixedQuality=true; balanced=false; nativeQuality=true; }
            if (arg=="--balanced") { fixedQuality=true; balanced=true; }
            if (arg=="--720p") fixed720=true;
            if (arg=="--taa") { metalFX=false; dynamic=false; }
            if (arg=="--metalfx") { metalFX=true; dynamic=false; }
            if (arg=="--adaptive") { metalFX=true; dynamic=true; }
        }
        if (meter && (!timedRun || compare || clipSecond>=0 || tileProfile || stillSecond>=0))
            throw std::runtime_error("--meter requires timed playback");
        if (burst && clipSecond<0) throw std::runtime_error("--burst needs a clip");
        if (freeze && !burst) throw std::runtime_error("--freeze needs a burst");
        if (burst) std::filesystem::create_directories(soak::documents()+"/lighting/burst");
        if (stillSecond >= 0) {
            if (compare || tileProfile || clipSecond>=0 || !shortRun || hold25)
                throw std::runtime_error("Use a standalone still");
            std::filesystem::create_directories(soak::documents()+"/lighting");
            fixedQuality=true;
            showPasses=false;
        }
        if (clipSecond >= 0)
        {
            if (compare || tileProfile || hold25 || !shortRun)
                throw std::runtime_error("Use a standalone clip capture");
            compare = true;
        }
        if (objectCulling && useMeshlets)
            throw std::runtime_error("Choose one culling mode");
#ifdef HMOBILE_CINEMATIC
        if (!compactScene && !objectCulling) useMeshlets=true;
#endif
        if (compactScene && useMeshlets)
            throw std::runtime_error("--compact-scene requires object culling");
        if (hold25 && (tileProfile || compare || !shortRun))
            throw std::runtime_error("--hold-25 requires a standalone short run");
#ifdef MGIP_GPU_SKINNING
        if (actorView && (hold25 || tileHeavy || clipSecond >= 0))
            throw std::runtime_error("Choose only one fixed camera");
#endif
        if (tileProfile && (compare || !shortRun))
            throw std::runtime_error("--tile-profile requires a standalone short run");
        if (cinematic) {
            preview = !timedRun && !compare && stillSecond<0 && !tileProfile && !hold25;
            fixedQuality=true;
            showPasses=false;
            if (!nativeQuality) fixed720=balanced=true;
            if (!compare && stillSecond<0 && !tileProfile && !hold25) leadIn=192;
        }
        if (fixed720) ceiling=2.f/3.f;
        if (fixedQuality || fixed720) dynamic=false;
        if (compare)
        {
            std::filesystem::create_directories(soak::documents() + "/lighting");
            metalFX=true;
            dynamic=false;
            shortRun=false;
        }
        if (!session) throw std::runtime_error(session.diagnostic);
        window = SDL_CreateWindow("Opticks", width, height,
            SDL_WINDOW_FULLSCREEN | SDL_WINDOW_METAL | SDL_WINDOW_HIGH_PIXEL_DENSITY);
        if (!window)
            throw std::runtime_error(SDL_GetError());
        surface = session.surfaceFactory->createSurface();
        metalSurface = dynamic_cast<rhi::metal::MetalSurface*>(surface.get());
        if (!metalSurface) throw std::runtime_error("Expected Metal surface");
        metalSurface->setFixedExtent({width, height});
        if (!session.renderer->initialize(window, *surface, true)
            || !session.renderer->support().probeGI)
            throw std::runtime_error("Metal HMobile hardware probes unavailable");
        const char* base = SDL_GetBasePath();
        if (!base) throw std::runtime_error(SDL_GetError());
        // Let UIKit finish presenting while the CPU prepares the scene.
        loading = std::async(std::launch::async, &Run::loadScene, this, std::string(base));
        // Initialize UIKit and the font while loading, before the first timed presentation.
        if (showPasses && !compare)
            soak::showStats(metalSurface->layer(), "OPTICKS   Loading Bistro...");
    }

    RuntimeSceneCandidate loadScene(std::string base)
    {
        GltfLoader loader;
        GltfModel model;
        if (!loader.load(base + "Scene/" HMOBILE_SCENE, model))
            throw std::runtime_error(loader.getLastError());
        std::ifstream path(base + "Scene/camera.bin", std::ios::binary);
        if (path)
        {
            path.seekg(0, std::ios::end);
            const std::streamoff bytes = path.tellg();
            constexpr std::streamoff stride = sizeof(CameraPose);
            if (bytes < 2*stride || bytes % stride || bytes > stride*trackHz*3600)
                throw std::runtime_error("Invalid camera track size");
            track.resize(bytes/stride);
            path.seekg(0);
            if (!path.read(reinterpret_cast<char*>(track.data()), bytes) ||
                path.peek() != std::char_traits<char>::eof())
                throw std::runtime_error("Invalid camera.bin");
            for (const auto& pose : track)
                for (float x : pose)
                    if (!std::isfinite(x)) throw std::runtime_error("Invalid camera coordinate");
            hasTrack = true;
            SDL_Log("Camera track %.2fs, preview loop=%d", double(track.size())/trackHz, preview);
        }
        glm::vec3 lo(1e30f), hi(-1e30f);
        for (const auto& mesh : model.meshes)
            for (size_t i=0; i+2<mesh.positions.size(); i+=3)
            {
                const auto p = glm::vec3(mesh.transform * glm::vec4(mesh.positions[i],
                    mesh.positions[i+1], mesh.positions[i+2], 1));
                lo = glm::min(lo,p);
                hi = glm::max(hi,p);
            }
        if (lo.x > hi.x) throw std::runtime_error("Empty benchmark scene");
        center = (lo+hi)*0.5f;
        radius = std::max(0.1f, glm::length(hi-lo));
        SceneAssetBuilder::BuildOptions options;
#ifndef HMOBILE_CINEMATIC
        options.buildMeshlets = useMeshlets;
#endif
        SDL_Log("Bistro geometry: %s", useMeshlets ? "meshlets" : "object bounds");
#ifdef MGIP_GPU_SKINNING
        const auto sceneDir = std::filesystem::path(base) / "Scene";
        actor = std::make_unique<animation::AnimationPlayer>(
            sceneDir / "skeleton.ozz", sceneDir / "dance.ozz", sceneDir / "actor.skin");
        const auto mesh = std::find_if(model.meshes.begin(), model.meshes.end(), [&](const auto& m) {
            return m.documentMeshIndex == int(actor->meshIndex());
        });
        if (mesh == model.meshes.end() || mesh->positions.size()/3*4 != actor->influences().size())
            throw std::runtime_error("Dance mesh does not match SKN1");
        const auto node = std::find_if(model.nodes.begin(), model.nodes.end(), [&](const auto& n) {
            return n.documentNodeIndex == mesh->documentNodeIndex;
        });
        if (node == model.nodes.end()) throw std::runtime_error("Dance node missing");
        actorWorld = node->worldTransform;
        mesh->tangents.assign(actor->influences().begin(), actor->influences().end());
        SDL_Log("Bistro dance mesh=%u duration=%.3fs", actor->meshIndex(), actor->duration());
#endif
        auto scene = SceneAssetBuilder::build(model, options);
#ifdef HMOBILE_CINEMATIC
        // The cutoff field is unused for opaque and blended draws.
        // Tag Bistro materials here, leaving mask tests intact.
        for (auto& material : scene.materials)
        {
            const auto& name=material.name;
            if (name=="GroveWater") { material.alphaCutoff=.375f; hasGrove=true; }
            if (name=="GroveSoil") material.alphaCutoff=.34375f;
            if (material.alphaMode==0 && (name.find("abric")!=std::string::npos ||
                name.find("urtain")!=std::string::npos || name.find("cloth")!=std::string::npos))
                material.alphaCutoff=.03125f;
            if (material.alphaMode==0)
            {
                // Use the unused opaque cutoff as a surface class, never on alpha masks.
                if (name.find("Cobble")!=std::string::npos || name.find("Pavement")!=std::string::npos)
                    material.alphaCutoff=name.find("Wet")!=std::string::npos ? .125f : .0625f;
                if (name.find("hrome")!=std::string::npos || name.find("ronze")!=std::string::npos ||
                    name.find("metal_clean")!=std::string::npos || name.find("Brushed_Metal")!=std::string::npos)
                    material.alphaCutoff=.25f;
            }
            if (material.alphaMode==2 && (name.find("lass")!=std::string::npos ||
                name.find("headlight")!=std::string::npos))
                material.alphaCutoff=reflectionMode ? .03125f : .0625f;
        }
        if (hasGrove)
        {
            std::ifstream input(base + "Scene/grass.bin", std::ios::binary);
            uint32_t header[4]{};
            if (!input.read(reinterpret_cast<char*>(header),sizeof(header)) ||
                header[0]!=0x31525347 || !header[1] || header[1]>65535 ||
                header[2]!=sizeof(GrassTile) || header[3]!=32)
                throw std::runtime_error("Invalid grass.bin, rebuild the woodland with tools/bistro_grove.py");
            // Submit an independent, depth-only subset of the unmodified
            // scene. Keep the original triangle winding, including mirrored
            // transforms. Holes are safe: the main pass always clears depth.
            if (!compactScene && !disableOccluders)
            {
                for (const auto& m : model.meshes)
                {
                    if (!m.effectiveVisible || m.materialIndex<0 || m.indices.empty()) continue;
                    const auto& mat=scene.materials.at(size_t(m.materialIndex));
                    if (mat.alphaMode!=0 || mat.alphaCutoff==.40625f || mat.alphaCutoff==.375f) continue;
#ifdef MGIP_GPU_SKINNING
                    if (m.documentMeshIndex==int(actor->meshIndex())) continue;
#endif
                    const auto vertex=[&](uint32_t i) {
                        const auto* v=m.positions.data()+size_t(i)*3;
                        return m.transform*glm::vec4(v[0],v[1],v[2],1.f);
                    };
                    for (size_t i=0;i+2<m.indices.size();i+=3)
                    {
                        const auto a=vertex(m.indices[i]), b=vertex(m.indices[i+1]), c=vertex(m.indices[i+2]);
                        const auto n=glm::cross(glm::vec3(b-a),glm::vec3(c-a));
                        // Only use actual faces of at least 0.5 square metres
                        // to seed Hi-Z. Smaller faces remain in every scene pass.
                        // The squared cross-product length is four times area squared.
                        if (glm::dot(n,n)<1.f) continue;
                        staticOccluders.insert(staticOccluders.end(),{a,b,c});
                    }
                }
                SDL_Log("Static opaque depth subset: %zu triangles", staticOccluders.size()/3);
            }
            grassTiles.resize(header[1]);
            if (!input.read(reinterpret_cast<char*>(grassTiles.data()),grassTiles.size()*sizeof(GrassTile)) ||
                input.peek()!=std::char_traits<char>::eof())
                throw std::runtime_error("Incomplete grass field");
            SDL_Log("Grass: %u tiles, 32x32 blades/m2, full density through 30 m",header[1]);
        }
#endif
#ifdef MGIP_GPU_SKINNING
        scene.meshes.at(size_t(mesh-model.meshes.begin())).skinned = true;
#endif
        shareStaticGeometry(scene);
        if (compactScene) compactStaticMeshes(scene);
#ifdef HMOBILE_CINEMATIC
        else if (hasGrove) improveStaticLocality(scene);
        if (useMeshlets) buildMobileMeshlets(scene);
#endif
        return prepareRuntimeScene(std::move(scene));
    }

    void upload(RuntimeSceneCandidate scene)
    {
        session.sceneUpload->executeUploadCommand([&](rhi::CommandBuffer& cmd) {
            binding = session.sceneUpload->commitSceneUploadPlan(scene.asset, scene.plan, cmd);
        });
        session.sceneUpload->waitForIdle();
        asset = std::move(scene.asset);
#if defined(HMOBILE_CINEMATIC) && defined(MGIP_GPU_SKINNING)
        for(const auto& mesh:asset.meshes) if(mesh.skinned)
        {
            if(!bindVertices.empty() || mesh.vertexOffset+size_t(mesh.vertexCount)*48>asset.vertexPayload.size())
                throw std::runtime_error("Expected one packed Bistro actor");
            bindVertices.resize(size_t(mesh.vertexCount)*12);
            std::memcpy(bindVertices.data(),asset.vertexPayload.data()+mesh.vertexOffset,bindVertices.size()*4);
            posedVertices=bindVertices;
            prepareInfluences();
        }
#endif
        asset.vertexPayload = {};
        asset.indexPayload = {};
        asset.texturePayload = {};
        asset.meshletPayloads.clear();
        asset.meshLodPayloads.clear();
#if HMOBILE_MOTION_NODE >= 0
        origin = asset.nodes.at(HMOBILE_MOTION_NODE).translation;
#endif
        if (meter)
        {
            luma.exceptions(std::ios::failbit | std::ios::badbit);
            overview.exceptions(std::ios::failbit | std::ios::badbit);
            luma.open(soak::documents()+"/luma.bin", std::ios::binary);
            overview.open(soak::documents()+"/overview.bin", std::ios::binary);
        }
        csv.exceptions(std::ios::failbit | std::ios::badbit);
        const char* reportFile = compare ? "/lighting.csv" : shortRun ? "/short.csv" : "/hmobile.csv";
#ifdef MGIP_GPU_SKINNING
        if (actorView && !compare) reportFile = "/actor-view.csv";
#endif
        if (tileProfile) reportFile = tileSplit ? "/tile-split.csv" : "/tile-profile.csv";
        if (hold25) reportFile = "/hold-25.csv";
        if (tileHeavy) reportFile = "/tile-heavy.csv";
        if (stillSecond>=0) reportFile="/still.csv";
        if (!preview)
        {
            csv.open(soak::documents() + reportFile);
            csv << "present_s,thermal,tier,footprint_mib,record_ms,profile_serial,gpu_span_ms,"
                   "render_width,render_height,display_width,display_height,"
                   "tlas_builds,tlas_refits,rt_instance_bytes,motion_node,metalfx,dynamic,"
                   "probe_trace,metalfx_written,tile,dropped_total,tile_gpu_ms,ddgi_gpu_ms,probe_budget,multi_bounce,skinned_actor,meshlets,metal_allocated_mib,compact_scene,lifetime_peak_mib,opaque_hiz,depth_gpu_ms,pyramid_gpu_ms,cull_gpu_ms,production_lighting,issued,undisplayed,startup_builds,profile_frame,profile_slot,rt_gpu_ms,final_gpu_ms,rt_encoded,exposure,playback,animation_s,csm_gpu_ms\n"
                << std::fixed << std::setprecision(7);
        }
        thermal = soak::thermal();
        if (thermal >= 3) throw std::runtime_error("Critical thermal state");
        metalMemory = soak::metalAllocatedMB(metalSurface->layer());
        memory = soak::footprintMB(peakMemory);
        policy.sample(thermal,0,0);
        soak::keepAwake(true);
        SDL_Log("HMobile %dx%d scene=%s", width, height, HMOBILE_SCENE);
        start = previous = Clock::now();
    }

    // The profiler already resolved the last completed slot. No new GPU queries or waits.
    void updateHud(const Row& row, double fps, double elapsed, bool done)
    {
        const auto begin = Clock::now();
        const auto data = session.telemetry->getRuntimeProfileSnapshot();
        char line[256];
        SDL_snprintf(line, sizeof(line), "OPTICKS   %5.1f FPS   %s %4.1fs", fps,
                     done ? "AVG" : "LIVE", elapsed);
        std::string text(line);
        SDL_snprintf(line, sizeof(line), "\n%s  %u×%u → %u×%u\n",
                     !metalFX ? "TAA" : encoded == presented ? "MetalFX" : "FX missing",
                     row.renderWidth, row.renderHeight, row.displayWidth, row.displayHeight);
        text += line;
        SDL_snprintf(line, sizeof(line), "DDGI  %u probes   Bounce %s\n",
                     row.probeBudget, row.multiBounce ? "ON" : "OFF");
        text += line;
        if (data.gpuValid)
        {
            SDL_snprintf(line, sizeof(line), "GPU span  %.2f ms   Record  %.2f ms\n",
                         data.gpuSpanMs, row.cpu);
            text += line;
        }
        else text += "Waiting for GPU timestamps\n";
        SDL_snprintf(line, sizeof(line), "\n%-23s%8s%8s", "PASS", "GPU ms", "CPU ms");
        text += line;
        for (size_t i=0; i<data.passNames.size(); ++i)
        {
            const auto& name = data.passNames[i];
            const char* title = name == "TAAResolvePass" && row.resolved ? "MetalFX Temporal" : name.c_str();
            char gpu[24] = "--", cpu[24] = "--";
            if (data.gpuValid && i<data.gpuPassAvailable.size() && data.gpuPassAvailable[i] &&
                i<data.gpuPassDurationsMs.size())
                SDL_snprintf(gpu, sizeof(gpu), "%.3f", data.gpuPassDurationsMs[i]);
            if (i<data.cpuPassDurationsMs.size() && data.cpuPassDurationsMs[i]>0)
                SDL_snprintf(cpu, sizeof(cpu), "%.3f", data.cpuPassDurationsMs[i]);
            SDL_snprintf(line, sizeof(line), "\n  %-21s%8s%8s", title, gpu, cpu);
            text += line;
        }
        soak::showStats(metalSurface->layer(), text.c_str());
        const double ms = std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
        hudCpuMs += ms;
        if (ms > hudPeakMs) hudPeakMs = ms;
        ++hudUpdates;
        if (done) SDL_Log("HUD updates=%u CPU total=%.3f ms per frame=%.5f ms peak=%.3f ms",
                          hudUpdates, hudCpuMs, hudCpuMs/presented, hudPeakMs);
    }

    void drain()
    {
        while (!pending.empty())
        {
            const auto& row = pending.front();
            const double t = row.stamp->seconds.load();
            if (t == 0) break;
            // UIKit may discard drawables before the view first becomes visible.
            // Preserve initial builds. After timing starts, any drop fails the report.
            // Burst frames are read back synchronously, never used for FPS.
            if (burst) { pending.pop_front(); continue; }
            if (!first && t < 0 && ++undisplayed <= 120)
            {
                startupBuilds += row.builds;
                pending.pop_front();
                continue;
            }
            if (first && t < 0 && ++consecutiveDrops <= 120)
            {
                if (++dropped == 1) SDL_Log("Dropped drawable: diagnostic run only");
                pending.pop_front();
                continue;
            }
            consecutiveDrops = 0;
            if (row.issued<=leadIn && t>0 && t==last)
            {
                // UIKit coalesced presentations during initialization.
                SDL_Log("Duplicate startup presentation at %.9f",t);
                ++dropped;
                pending.pop_front();
                continue;
            }
            if (t <= last)
            {
                SDL_Log("Presentation invalid: t=%.9f last=%.9f", t, last);
                throw std::runtime_error("Dropped or non-monotonic presentation");
            }
            if (!first) SDL_Log("First presentation after %u undisplayed drawables", undisplayed);
            last = t;
            lastPresentedIndex=row.issued;
            if (row.issued>leadIn && !playbackStart) playbackStart=t;
            if (!first) first = windowStart = t;
            else ++frames;
            if (!preview) csv << t << ',' << row.thermal << ',' << row.tier << ',' << row.memory << ','
                << row.cpu << ',' << row.serial << ',' << row.gpu << ','
                << row.renderWidth << ',' << row.renderHeight << ','
                << row.displayWidth << ',' << row.displayHeight << ','
                << (row.builds + startupBuilds) << ',' << row.refits << ',' << row.bytes << ','
                << HMOBILE_MOTION_NODE << ',' << metalFX << ',' << dynamic << ','
                << row.probeTrace << ',' << row.resolved << ','
#ifdef HMOBILE_APPLE_TILE
                << 1
#else
                << 0
#endif
                << ',' << dropped << ',' << row.tileGpu << ',' << row.ddgiGpu
                << ',' << row.probeBudget
                << ',' << row.multiBounce << ',' << (row.animated ? 1 : 0) << ',' << useMeshlets << ',' << row.metalMemory << ',' << compactScene << ',' << row.peakMemory << ',' << row.hiz
                << ',' << row.depthGpu << ',' << row.pyramidGpu << ',' << row.cullGpu << ',' << row.productionLighting
                << ',' << row.issued << ',' << undisplayed << ',' << startupBuilds
                << ',' << row.profileFrame << ',' << row.profileSlot
                << ',' << row.reflectionGpu << ',' << row.finalGpu << ',' << row.reflected << ',' << row.exposure << ',' << (row.issued>leadIn) << ',' << row.animation << ',' << row.shadowGpu << '\n';
            if (meter && row.issued>leadIn)
            {
                // Exactly one record per playback CSV row, even on a long frame.
                const auto* pixels = soak::readLuma(row.issued);
                if (row.animation < 500.)
                    luma.write(reinterpret_cast<const char*>(pixels), soak::lumaBytes);
                std::array<unsigned char, 32*18> small{};
                for (unsigned y=0; y<18; ++y)
                    for (unsigned x=0; x<32; ++x)
                    {
                        unsigned sum=0;
                        for (unsigned j=0; j<4; ++j)
                            for (unsigned i=0; i<4; ++i)
                                sum+=pixels[(4*y+j)*128+4*x+i];
                        small[y*32+x]=(sum+8)/16;
                    }
                overview.write(reinterpret_cast<const char*>(small.data()),small.size());
            }
            ++presented;
            encoded += row.resolved;
            if (showPasses && !compare)
            {
                if (!hudStart) hudStart = t;
                else ++hudFrames;
                const bool done = t-first >= (shortRun ? 30. : 3600.);
                if (t-hudStart >= 0.5 || done)
                {
                    const double fps = done ? (presented-1)/(t-first) : hudFrames/(t-hudStart);
                    updateHud(row, fps, t-first, done);
                    hudFrames = 0;
                    hudStart = t;
                }
            }
            startupBuilds = 0;
            if (row.gpu > 0) { gpuSum += row.gpu; ++samples; }
            pending.pop_front();
            if (t-windowStart >= 1.)
            {
                thermal = soak::thermal();
                metalMemory = soak::metalAllocatedMB(metalSurface->layer());
                memory = soak::footprintMB(peakMemory);
                policy.sample(thermal, frames/(t-windowStart), samples ? gpuSum/samples : 0.);
                if (!preview) csv.flush();
                if (meter) { luma.flush(); overview.flush(); }
                windowStart = t;
                samples = frames = 0;
                gpuSum = 0;
            }
            if (thermal >= 3) throw std::runtime_error("Critical thermal state");
            if (!preview && stillSecond<0 && playbackStart && t-playbackStart >= (shortRun ? 30. : 3600.))
            {
                csv.close();
                if (meter) { luma.close(); overview.close(); }
                SDL_Log("Opticks completed %.3f seconds (startup %.3f)", t-playbackStart,playbackStart-first);
                soak::keepAwake(false);
                finished = true;
                return;
            }
        }
        if (pending.size() > 120) throw std::runtime_error("No drawable presentation callbacks");
    }

    void tick()
    {
        if (finished) { SDL_Delay(100); return; }
        if (loading.valid())
        {
            if (loading.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return;
            upload(loading.get());
        }
        drain();
        if (finished) return;
        soak::fitDrawable(metalSurface->layer(), width, height);
        const auto now = Clock::now();
        const unsigned settle = burst ? 192 : 32;
        constexpr const char* names[] = {"full", "no-local", "local", "sun", "all-lights", "repeat"};
        constexpr int modes[] = {0, 17, 14, 15, 16, 0};
        unsigned step = comparisonFrame / settle;
        const unsigned clipFrames = burst ? 24 : 60;
        const bool clip = clipSecond >= 0;
        if (compare && (clip ? comparisonFrame >= settle + clipFrames : step >= std::size(names)))
        {
            soak::keepAwake(false);
            finished = true;
            SDL_Log("Lighting comparison complete");
            return;
        }
        // Pace simulation from completed presentations. Buffer acquisition
        // jitter must not change camera speed or the actor's relative phase.
        if (leadIn && issuedFrames>leadIn)
        {
            animationTime+=1./60.;
            if (playbackStart)
            {
                const double target=(last-playbackStart)+(issuedFrames+1-lastPresentedIndex)/60.;
                animationTime+=std::clamp((target-animationTime)*.10,-.001,.001);
            }
        }
        // Warm history at the first pose, then step camera and animation together.
        const float t = stillSecond>=0 ? float(stillSecond) : clip ? float(clipSecond) + (freeze ? 0.f : float(std::max(comparisonFrame, settle)-settle)/60.f)
                           : compare ? 10.f : leadIn ? float(animationTime) : std::chrono::duration<float>(now-start).count();
        const float a = tileProfile ? 0.f : t*0.105f;
        glm::vec3 eye = center + radius * glm::vec3(0.62f*std::sin(a),
            0.14f+0.08f*std::sin(2*a),0.62f*std::cos(a));
        auto target = center;
        if (hasTrack)
        {
            // Wrap in double precision before interpolating. Keep the actor,
            // temporal history and exposure running across the camera seam.
            const double elapsed = leadIn ? animationTime + tourOffset : double(t);
            double frame = tileProfile ? 0. : std::fmod(elapsed * trackHz, double(track.size()));
            if (tileHeavy || hold25) frame = 25.f * 60.f;
#ifdef MGIP_GPU_SKINNING
            if (actorView && !compare) frame = 0.f;
#endif
            const auto index = size_t(frame) % track.size();
            const auto& p = track[index];
            const auto& q = track[(index + 1) % track.size()];
            const float u = float(frame - std::floor(frame));
            eye = glm::mix(glm::vec3(p[0],p[1],p[2]), glm::vec3(q[0],q[1],q[2]), u);
            const float yaw = glm::radians(p[3] + u * std::remainder(q[3]-p[3], 360.f));
            const float pitch = glm::radians(glm::mix(p[4],q[4],u));
            target = eye + glm::vec3(std::cos(yaw)*std::cos(pitch), std::sin(pitch),
                                     std::sin(yaw)*std::cos(pitch));
        }
        if (reflectionView)
        {
            // Low fixed camera across the damp pavement. Only the actor moves.
            eye=glm::vec3(-21.73f,.52f,5.24f);
            target=glm::vec3(-20.99f,.24f,8.82f);
        }
        auto proj = glm::perspectiveRH_NO(glm::radians(60.f),float(width)/height,
                                         radius*0.0001f,radius*10.f);
        for (int i=0;i<4;++i) proj[i][2]=(proj[i][3]-proj[i][2])*0.5f;
        shaderio::CameraUniforms camera{};
        populateCameraUniforms(glm::lookAtRH(eye,target,glm::vec3(0,1,0)),proj,eye,camera);
#ifdef HMOBILE_CINEMATIC
        // These caster-bias lanes are unused on the non-shadow camera.
        // Supplying both times also handles frozen captures and missed intervals.
        if (hasGrove)
        {
            const float windTime=t + (leadIn ? float(tourOffset) : 0.f);
            camera.shadowConstantBias=windTime;
            camera.shadowDirectionAndSlopeBias.x=issuedFrames ? previousWindTime : windTime;
            camera.shadowDirectionAndSlopeBias.y=1.f;
            // Keep the full projection. z is the centered crop width in
            // texels, w fades the distant receivers before reaching the grove.
            camera.shadowDirectionAndSlopeBias.z=eye.z < -19.f ? (fullShadow ? 4096.f : 1536.f) : 0.f;
            camera.shadowDirectionAndSlopeBias.w=fullShadow ? 0.f : 1.f-glm::smoothstep(-19.f,-11.f,eye.z);
            previousWindTime=windTime;
        }
#endif
        RenderParams params{};
        params.viewportSize={uint32_t(width),uint32_t(height)};
        params.cameraUniforms=&camera;
        params.grassTiles=nearbyGrass(eye);
        // Only views from the grove towards the dense town pay for Hi-Z.
        // Prepare the immutable buffer and pipeline during loading. Even at
        // the far end of the path, town geometry overlaps densely in screen space.
        if (issuedFrames < 3 || (eye.z < -27.f && target.z-eye.z > .15f))
            params.staticOccluders=staticOccluders;
#ifdef MGIP_GPU_SKINNING
#ifdef HMOBILE_CINEMATIC
        std::copy_n(skinning.skinPalette,65,skinning.previousPalette);
#endif
        params.skinning = &skinning;
        params.dynamicCasterBounds = actor->sample(
            leadIn ? float(std::fmod(animationTime+actorTimeOffset, double(actor->duration()))) : t+actorTimeOffset,
            actorWorld, skinning.skinPalette);
#ifdef HMOBILE_CINEMATIC
        if (!poseCount) std::copy_n(skinning.skinPalette,65,skinning.previousPalette);
        poseRayMesh();
        params.posedVertices=posedVertices;
#endif
        if (poseCount++ % 120u == 0u && !preview)
        {
            const auto b = params.dynamicCasterBounds;
            SDL_Log("Dance t=%.3f center=%.3f,%.3f,%.3f radius=%.3f", t, b.x, b.y, b.z, b.w);
        }
#endif
#if HMOBILE_MOTION_NODE >= 0
        if (rtRevision)
        {
            RuntimeNodeUpdate change{};
            change.node=HMOBILE_MOTION_NODE;
            change.runtimeIdentity=asset.nodes.at(change.node).runtimeIdentity;
            change.translation=origin+glm::vec3(0.25f*std::sin(t),0,0);
            const RuntimeSceneUpdate update{.nodes=std::span(&change,1)};
            auto error=session.sceneUpload->updateRuntimeScene(asset,binding,update);
            if (error && std::string_view(error).starts_with("RT scene readers pending"))
            {
                session.sceneUpload->waitForRuntimeSceneReaders();
                error=session.sceneUpload->updateRuntimeScene(asset,binding,update);
            }
            if (error) throw std::runtime_error(error);
        }
#endif
        if (compare && !clip)
        {
            params.debugOptions.iblDebugMode = modes[step];
            params.debugOptions.enableAdaptiveExposure = false;
            params.debugOptions.postExposure = 1.f;
        }
        if (tileSplit)
        {
            // Interleave short diagnostic windows to limit GPU clock drift between views.
            constexpr int views[] = {0, 5, 5, 5, 5, 14, 15, 11, 17, 0};
            constexpr uint8_t masks[] = {3, 3, 1, 2, 0, 3, 3, 3, 3, 3};
            const unsigned phase = unsigned((last - first) * 2.0) % 10;
            constexpr int heavyViews[] = {0, 5, 5, 5, 5, 0, 18, 11, 17, 0};
            params.debugOptions.iblDebugMode = tileHeavy ? heavyViews[phase] : views[phase];
            params.debugOptions.tileDrawMask = tileHeavy && phase == 5 ? 1 : masks[phase];
        }
        else if (tileProfile)
        {
            // Each five-second window includes geometry and the same tile attachments.
            // Bracket the diagnostic views with the complete lighting path.
            constexpr int views[] = {0, 5, 14, 15, 11, 0};
            const unsigned phase = std::min(5u, unsigned((last - first) / 5.0));
            params.debugOptions.iblDebugMode = views[phase];
        }
        params.debugOptions.productionLighting = !diagnosticLighting && !tileProfile && !params.debugOptions.iblDebugMode;
        params.sceneLights=asset.lights;
        params.sceneLightSceneNodes=asset.nodes;
        params.timeSeconds=t;
        params.deltaTime=(clip || stillSecond>=0) ? 1.f/60.f : std::chrono::duration<float>(now-previous).count();
        previous=now;
        params.lightSettings.direction=glm::normalize(glm::vec3(0.23f,-1.f,-0.12f));
#if HMOBILE_MOTION_NODE >= 0
        params.lightSettings.direction=glm::normalize(glm::vec3(0.35f*std::cos(a),-1.f,0.35f*std::sin(a)));
#endif
        params.lightSettings.color=glm::vec3(5.f,4.7f,4.25f);
        RendererSettings settings{};
        settings.common.renderScale=ceiling;
#ifdef HMOBILE_CINEMATIC
        settings.common.bloom=true;
        params.debugOptions.bistroReflectionMode=reflectionMode;
        params.debugOptions.enableAdaptiveExposure=false;
        if ((!compare || clip) && !tileProfile)
        {
            if (exposureSample>0)
            {
                float goal=std::clamp(exposureSample,1.05f,2.35f);
                float rate=goal<exposure ? 2.8f : 1.6f;
                exposure+=(goal-exposure)*(1-std::exp(-rate*std::min(params.deltaTime,.1f)));
            }
            const float fade=leadIn ? glm::smoothstep(130.f,191.f,float(issuedFrames)) : 1.f;
            params.debugOptions.postExposure=exposure*fade;
        }
        params.debugOptions.tonemapMode=1;
        params.debugOptions.colorSaturation=1.17f;
        params.debugOptions.colorContrast=1.16f;
        params.debugOptions.colorGamma=.97f;
        params.debugOptions.vignetteIntensity=0.085f;
        params.debugOptions.bloomThreshold=1.45f;
        params.debugOptions.bloomIntensity=.031f;
        params.lightSettings.color=glm::vec3(5.24f,4.61f,3.84f);
#endif
        HMobileSettings config{};
        config.probeGI=true;
        config.opaqueHiZ=opaqueHiZ || !params.staticOccluders.empty();
        params.debugOptions.enableGPUMeshletOcclusionCulling = useMeshlets && config.opaqueHiZ;
        config.sustainedTier=(compare || fixedQuality) ? HMobileTier::sustainable : policy.tier();
        if (balanced && (!cinematic || issuedFrames>=144)) config.probeUpdateCap=32u;
        config.metalFX=metalFX;
        config.dynamicResolution=dynamic;
        settings.pipeline=config;
        auto& row=pending.emplace_back();
        if (clip)
        {
            if (comparisonFrame >= settle)
            {
                char name[32];
                SDL_snprintf(name, sizeof(name), "clip%02d-%03u", clipSecond, comparisonFrame-settle);
                clipName = burst ? "burst/" + std::to_string(comparisonFrame-settle) : name;
                row.capture = clipName.c_str(); // Used synchronously inside ObserveFrame.
            }
            ++comparisonFrame;
        }
        else if (compare && ++comparisonFrame % settle == 0) row.capture = names[step];
        row.issued=++issuedFrames;
        if (stillSecond>=0 && issuedFrames==192) {
            row.capture = stillSecond ? "quality25" : "quality0";
            finished=true;
            soak::keepAwake(false);
        }
        row.animated=params.skinning != nullptr;
        row.thermal=thermal;
        row.memory=memory;
        row.metalMemory=metalMemory;
        row.peakMemory=peakMemory;
        row.tier=int(*config.sustainedTier);
        RenderOutput output{};
        const auto begin=Clock::now();
        {
            ObserveFrame scope(row, meter);
            session.renderer->record({&params,&settings},output);
        }
        if(cinematic)
        {
            if (reflectionMode && !output.reflectionsEncoded) throw std::runtime_error("Missing reflection pass");
            exposureSample=output.meteredExposure;
        }
        row.cpu=std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
        if (!output.recorded || output.usedRasterFallback)
            throw std::runtime_error(output.diagnostic ? output.diagnostic : "Frame failed");
        if (lightingSamples < 4 && t >= lightingSamples * 3.f)
        {
            ++lightingSamples;
            const auto stats = session.telemetry->getRendererRuntimeStats();
            if (useMeshlets)
            {
                SDL_Log("Active meshlets: %u, triangles: %u", stats.meshletCount, stats.meshletTriangleCount);
                if (!stats.meshletCount && lightingSamples > 1)
                    throw std::runtime_error("Requested meshlet draw stream is inactive");
            }
            if (session.telemetry->isGPUCullingStatsValid())
            {
                const auto& c = session.telemetry->getLastGPUCullingStats();
                SDL_Log("GPU culling: total=%u visible=%u frustum=%u occluded=%u",
                        c.totalCount, c.visibleCount, c.frustumCulledCount, c.occlusionCulledCount);
            }
            const auto& lights = stats.clusteredLightingDiagnostics;
            SDL_Log("Lighting: scene=%zu point=%u spot=%u clustered=%d ready=%d refs=%u max=%u overflow=%u IBL=%d",
                    asset.lights.size(), lights.activePointLights, lights.activeSpotLights,
                    lights.enabled, lights.descriptorsReady, lights.appendedLightReferences,
                    lights.maxOccupancy, lights.overflowClusterCount, stats.iblDiagnostics.loaded);
        }
        const auto gi=session.giDebug->getDDGIConfig();
        if (!gi.enabled || !gi.usesHardwareProbes())
            throw std::runtime_error("Hardware DDGI was disabled");
        row.hiz=config.opaqueHiZ;
        row.probeBudget=gi.maxUpdatedProbesPerFrame;
        row.multiBounce=gi.hardwareProbeMultiBounce;
        row.renderWidth=output.renderExtent.width;
        row.probeTrace=output.probeTraceEncoded;
        row.reflected=output.reflectionsEncoded;
        row.exposure=params.debugOptions.postExposure;
        row.animation=t;
        row.resolved=output.metalFXWritten;
        if (rtRevision != output.rtRevision)
        {
            rtRevision=output.rtRevision;
            row.builds=output.tlasBuilds;
            row.refits=output.tlasRefits;
            row.bytes=output.rtInstanceBytes;
        }
        row.productionLighting = params.debugOptions.productionLighting;
        row.renderHeight=output.renderExtent.height;
        const auto display=session.displayControl->getDisplayExtent();
        if (display.width != width || display.height != height ||
            (!dynamic && (row.renderWidth != uint32_t(width * ceiling) ||
                          row.renderHeight != uint32_t(height * ceiling))))
            throw std::runtime_error("Unexpected benchmark resolution");
        row.displayWidth=display.width;
        row.displayHeight=display.height;
        if (preview) return;
        const auto data=session.telemetry->getRuntimeProfileSnapshot();
        if (data.gpuValid && data.identity.executionSerial != serial)
        {
            row.serial=serial=data.identity.executionSerial;
            row.profileFrame=data.identity.frameNumber;
            row.profileSlot=data.identity.slot;
            row.gpu=data.gpuSpanMs;
            for (size_t i=0; i<data.passNames.size() && i<data.gpuPassDurationsMs.size(); ++i)
            {
                if (i>=data.gpuPassAvailable.size() || !data.gpuPassAvailable[i]) continue;
                if (data.passNames[i] == "BistroRTReflection") row.reflectionGpu = data.gpuPassDurationsMs[i];
                if (data.passNames[i] == "CSMShadow") row.shadowGpu = data.gpuPassDurationsMs[i];
                if (data.passNames[i] == "FinalColor") row.finalGpu = data.gpuPassDurationsMs[i];
                if (data.passNames[i] == "DepthPrepass") row.depthGpu = data.gpuPassDurationsMs[i];
                if (data.passNames[i] == "DepthPyramid") row.pyramidGpu = data.gpuPassDurationsMs[i];
                if (data.passNames[i] == "Culling") row.cullGpu = data.gpuPassDurationsMs[i];
                if (data.passNames[i] == "TileDeferred") row.tileGpu = data.gpuPassDurationsMs[i];
                if (data.passNames[i] == "FlaxDDGIPass") row.ddgiGpu = data.gpuPassDurationsMs[i];
            }
            if (shortRun && serial % 60 == 30)
            {
                SDL_Log("Profile %llu span=%.3f MetalFX=%d", (unsigned long long)serial, row.gpu, row.resolved);
                for (size_t i=0; i<data.passNames.size() && i<data.gpuPassDurationsMs.size(); ++i)
                    if (data.gpuPassDurationsMs[i] > 0.03)
                        SDL_Log("Pass %s %.3f", data.passNames[i].c_str(), data.gpuPassDurationsMs[i]);
            }
        }
    }
};
}

SDL_AppResult SDL_AppInit(void** state, int argc, char** argv)
{
    try
    {
        if (!SDL_Init(SDL_INIT_VIDEO)) throw std::runtime_error(SDL_GetError());
        auto run=std::make_unique<Run>();
        run->init(argc,argv);
        *state=run.release();
        return SDL_APP_CONTINUE;
    }
    catch (const std::exception& e) { SDL_Log("Startup failed: %s",e.what()); return SDL_APP_FAILURE; }
}

SDL_AppResult SDL_AppIterate(void* state)
{
    try { static_cast<Run*>(state)->tick(); return SDL_APP_CONTINUE; }
    catch (const std::exception& e) { SDL_Log("Run failed: %s",e.what()); return SDL_APP_FAILURE; }
}

SDL_AppResult SDL_AppEvent(void*, SDL_Event* event)
{
    if (event->type==SDL_EVENT_QUIT || event->type==SDL_EVENT_WILL_ENTER_BACKGROUND)
        return SDL_APP_SUCCESS;
    return SDL_APP_CONTINUE;
}

void SDL_AppQuit(void* state, SDL_AppResult) { delete static_cast<Run*>(state); }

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
#include <cmath>
#include <deque>
#include <map>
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
    bool multiBounce{}, probeTrace{}, resolved{}, animated{}, productionLighting{};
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
    explicit ObserveFrame(Row& row)
    {
        current = &row;
        rhi::metal::capturePresentation = row.capture != nullptr;
        rhi::metal::presentObserver = observe;
    }
    ~ObserveFrame()
    {
        rhi::metal::presentObserver = nullptr;
        rhi::metal::capturePresentation = false;
        rhi::metal::capturedUpscale = nullptr;
        current = nullptr;
    }
};

struct Run
{
    SDL_Window* window{};
    SceneUploadResult binding;
    std::unique_ptr<rhi::Surface> surface;
    RendererCreateResult session = RendererFactory::create(RendererType::hmobile,
        rhi::BackendType::metal, {.gtao=false, .ssr=false, .bloom=false, .history=true});
    SceneAsset asset;
    glm::vec3 origin{};
    uint64_t rtRevision{}, startupBuilds{};
    unsigned undisplayed{}, dropped{}, consecutiveDrops{};
    glm::vec3 center{};
    // tools/android/bake_camera.py writes 120 seconds of XYZ, yaw and pitch.
    std::array<std::array<float, 5>, 7200> track{};
    bool hasTrack{}, useMeshlets{}, compactScene{}, opaqueHiZ{};
#ifdef MGIP_GPU_SKINNING
    std::unique_ptr<animation::AnimationPlayer> actor;
    glm::mat4 actorWorld{1.f};
    shaderio::SkinningUniforms skinning{};
    unsigned poseCount{};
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
    std::ofstream csv;
    Clock::time_point start, previous;
    std::future<RuntimeSceneCandidate> loading;
    unsigned lightingSamples{};
    bool shortRun{true}, finished{}, compare{}, tileProfile{}, tileSplit{}, tileHeavy{}, hold25{}, diagnosticLighting{};
    unsigned presented{}, encoded{};
    uint64_t issuedFrames{};
    int clipSecond{-1};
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
        for (int i=1; i<argc; ++i)
        {
            const std::string_view arg(argv[i]);
#ifdef MGIP_GPU_SKINNING
            if (arg=="--actor-view") actorView=true;
#endif
            if (arg=="--tile-profile") tileProfile=true;
            if (arg=="--diagnostic-lighting") diagnosticLighting=true;
            if (arg=="--hold-25") hold25=true;
            if (arg=="--tile-heavy") tileProfile=tileSplit=tileHeavy=true;
            if (arg=="--tile-split") tileProfile=tileSplit=true;
            if (arg=="--compact-scene") compactScene=true;
            if (arg=="--opaque-hiz") opaqueHiZ=true;
            if (arg=="--meshlets") useMeshlets=true;
            if (arg=="--lighting") compare=true;
            if (arg=="--clip-opening" || arg=="--clip-25")
            {
                if (clipSecond >= 0) throw std::runtime_error("Choose one clip");
                clipSecond = arg=="--clip-opening" ? 0 : 25;
            }
            if (arg=="--soak") shortRun=false;
            if (arg=="--no-hud") showPasses=false;
            if (arg=="--short") shortRun=true;
            if (arg=="--quality") { fixedQuality=true; balanced=false; }
            if (arg=="--balanced") { fixedQuality=true; balanced=true; }
            if (arg=="--720p") fixed720=true;
            if (arg=="--taa") { metalFX=false; dynamic=false; }
            if (arg=="--metalfx") { metalFX=true; dynamic=false; }
            if (arg=="--adaptive") { metalFX=true; dynamic=true; }
        }
        if (clipSecond >= 0)
        {
            if (compare || tileProfile || hold25 || !shortRun)
                throw std::runtime_error("Use a standalone clip capture");
            compare = true;
        }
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
            if (!path.read(reinterpret_cast<char*>(track.data()), sizeof(track)) ||
                path.peek() != std::char_traits<char>::eof())
                throw std::runtime_error("Invalid camera.bin");
            hasTrack = true;
            SDL_Log("Loaded 120-second camera track");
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
        options.buildMeshlets = useMeshlets;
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
#ifdef MGIP_GPU_SKINNING
        scene.meshes.at(size_t(mesh-model.meshes.begin())).skinned = true;
#endif
        shareStaticGeometry(scene);
        if (compactScene) compactStaticMeshes(scene);
        return prepareRuntimeScene(std::move(scene));
    }

    void upload(RuntimeSceneCandidate scene)
    {
        session.sceneUpload->executeUploadCommand([&](rhi::CommandBuffer& cmd) {
            binding = session.sceneUpload->commitSceneUploadPlan(scene.asset, scene.plan, cmd);
        });
        session.sceneUpload->waitForIdle();
        asset = std::move(scene.asset);
        asset.vertexPayload = {};
        asset.indexPayload = {};
        asset.texturePayload = {};
        asset.meshletPayloads.clear();
        asset.meshLodPayloads.clear();
#if HMOBILE_MOTION_NODE >= 0
        origin = asset.nodes.at(HMOBILE_MOTION_NODE).translation;
#endif
        csv.exceptions(std::ios::failbit | std::ios::badbit);
        const char* reportFile = compare ? "/lighting.csv" : shortRun ? "/short.csv" : "/hmobile.csv";
#ifdef MGIP_GPU_SKINNING
        if (actorView && !compare) reportFile = "/actor-view.csv";
#endif
        if (tileProfile) reportFile = tileSplit ? "/tile-split.csv" : "/tile-profile.csv";
        if (hold25) reportFile = "/hold-25.csv";
        if (tileHeavy) reportFile = "/tile-heavy.csv";
        csv.open(soak::documents() + reportFile);
        csv << "present_s,thermal,tier,footprint_mib,record_ms,profile_serial,gpu_span_ms,"
               "render_width,render_height,display_width,display_height,"
               "tlas_builds,tlas_refits,rt_instance_bytes,motion_node,metalfx,dynamic,"
               "probe_trace,metalfx_written,tile,dropped_total,tile_gpu_ms,ddgi_gpu_ms,probe_budget,multi_bounce,skinned_actor,meshlets,metal_allocated_mib,compact_scene,lifetime_peak_mib,opaque_hiz,depth_gpu_ms,pyramid_gpu_ms,cull_gpu_ms,production_lighting,issued,undisplayed,startup_builds,profile_frame,profile_slot\n"
            << std::fixed << std::setprecision(7);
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
            if (t <= last)
            {
                SDL_Log("Presentation invalid: t=%.9f last=%.9f", t, last);
                throw std::runtime_error("Dropped or non-monotonic presentation");
            }
            if (!first) SDL_Log("First presentation after %u undisplayed drawables", undisplayed);
            last = t;
            if (!first) first = windowStart = t;
            else ++frames;
            csv << t << ',' << row.thermal << ',' << row.tier << ',' << row.memory << ','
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
                << ',' << row.multiBounce << ',' << (row.animated ? 1 : 0) << ',' << useMeshlets << ',' << row.metalMemory << ',' << compactScene << ',' << row.peakMemory << ',' << opaqueHiZ
                << ',' << row.depthGpu << ',' << row.pyramidGpu << ',' << row.cullGpu << ',' << row.productionLighting
                << ',' << row.issued << ',' << undisplayed << ',' << startupBuilds
                << ',' << row.profileFrame << ',' << row.profileSlot << '\n';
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
                csv.flush();
                windowStart = t;
                samples = frames = 0;
                gpuSum = 0;
            }
            if (thermal >= 3) throw std::runtime_error("Critical thermal state");
            if (t-first >= (shortRun ? 30. : 3600.))
            {
                csv.close();
                SDL_Log("Opticks completed %.3f seconds", t-first);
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
        constexpr unsigned settle = 32;
        constexpr const char* names[] = {"full", "no-local", "local", "sun", "all-lights", "repeat"};
        constexpr int modes[] = {0, 17, 14, 15, 16, 0};
        unsigned step = comparisonFrame / settle;
        constexpr unsigned clipFrames = 60;
        const bool clip = clipSecond >= 0;
        if (compare && (clip ? comparisonFrame >= settle + clipFrames : step >= std::size(names)))
        {
            soak::keepAwake(false);
            finished = true;
            SDL_Log("Lighting comparison complete");
            return;
        }
        // Warm history at the first pose, then step camera and animation together.
        const float t = clip ? float(clipSecond) + float(std::max(comparisonFrame, settle)-settle)/60.f
                           : compare ? 10.f : std::chrono::duration<float>(now-start).count();
        const float a = tileProfile ? 0.f : t*0.105f;
        glm::vec3 eye = center + radius * glm::vec3(0.62f*std::sin(a),
            0.14f+0.08f*std::sin(2*a),0.62f*std::cos(a));
        auto target = center;
        if (hasTrack)
        {
            float frame = tileProfile ? 0.f : std::fmod(t, 120.f) * 60.f;
            if (tileHeavy || hold25) frame = 25.f * 60.f;
#ifdef MGIP_GPU_SKINNING
            if (actorView && !compare) frame = 0.f;
#endif
            const auto index = size_t(frame) % track.size();
            const auto& p = track[index];
            const auto& q = track[(index + 1) % track.size()];
            const float u = frame - std::floor(frame);
            eye = glm::mix(glm::vec3(p[0],p[1],p[2]), glm::vec3(q[0],q[1],q[2]), u);
            const float yaw = glm::radians(p[3] + u * std::remainder(q[3]-p[3], 360.f));
            const float pitch = glm::radians(glm::mix(p[4],q[4],u));
            target = eye + glm::vec3(std::cos(yaw)*std::cos(pitch), std::sin(pitch),
                                     std::sin(yaw)*std::cos(pitch));
        }
        auto proj = glm::perspectiveRH_NO(glm::radians(60.f),float(width)/height,
                                         radius*0.0001f,radius*10.f);
        for (int i=0;i<4;++i) proj[i][2]=(proj[i][3]-proj[i][2])*0.5f;
        shaderio::CameraUniforms camera{};
        populateCameraUniforms(glm::lookAtRH(eye,target,glm::vec3(0,1,0)),proj,eye,camera);
        RenderParams params{};
        params.viewportSize={uint32_t(width),uint32_t(height)};
        params.cameraUniforms=&camera;
#ifdef MGIP_GPU_SKINNING
        params.skinning = &skinning;
        params.dynamicCasterBounds = actor->sample(t, actorWorld, skinning.skinPalette);
        if (poseCount++ % 120u == 0u)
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
        params.deltaTime=clip ? 1.f/60.f : std::chrono::duration<float>(now-previous).count();
        previous=now;
        params.lightSettings.direction=glm::normalize(glm::vec3(0.23f,-1.f,-0.12f));
#if HMOBILE_MOTION_NODE >= 0
        params.lightSettings.direction=glm::normalize(glm::vec3(0.35f*std::cos(a),-1.f,0.35f*std::sin(a)));
#endif
        params.lightSettings.color=glm::vec3(5.f,4.7f,4.25f);
        RendererSettings settings{};
        settings.common.renderScale=ceiling;
        HMobileSettings config{};
        config.probeGI=true;
        config.opaqueHiZ=opaqueHiZ;
        config.sustainedTier=(compare || fixedQuality) ? HMobileTier::sustainable : policy.tier();
        if (balanced) config.probeUpdateCap=32u;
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
                clipName = name;
                row.capture = clipName.c_str(); // Used synchronously inside ObserveFrame.
            }
            ++comparisonFrame;
        }
        else if (compare && ++comparisonFrame % settle == 0) row.capture = names[step];
        row.issued=++issuedFrames;
        row.animated=params.skinning != nullptr;
        row.thermal=thermal;
        row.memory=memory;
        row.metalMemory=metalMemory;
        row.peakMemory=peakMemory;
        row.tier=int(*config.sustainedTier);
        RenderOutput output{};
        const auto begin=Clock::now();
        {
            ObserveFrame scope(row);
            session.renderer->record({&params,&settings},output);
        }
        row.cpu=std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
        if (!output.recorded || output.usedRasterFallback)
            throw std::runtime_error(output.diagnostic ? output.diagnostic : "Frame failed");
        if (lightingSamples < 4 && t >= lightingSamples * 3.f)
        {
            ++lightingSamples;
            const auto stats = session.telemetry->getRendererRuntimeStats();
            const auto& lights = stats.clusteredLightingDiagnostics;
            SDL_Log("Lighting: scene=%zu point=%u spot=%u clustered=%d ready=%d refs=%u max=%u overflow=%u IBL=%d",
                    asset.lights.size(), lights.activePointLights, lights.activeSpotLights,
                    lights.enabled, lights.descriptorsReady, lights.appendedLightReferences,
                    lights.maxOccupancy, lights.overflowClusterCount, stats.iblDiagnostics.loaded);
        }
        const auto gi=session.giDebug->getDDGIConfig();
        if (!gi.enabled || !gi.usesHardwareProbes())
            throw std::runtime_error("Hardware DDGI was disabled");
        row.probeBudget=gi.maxUpdatedProbesPerFrame;
        row.multiBounce=gi.hardwareProbeMultiBounce;
        row.renderWidth=output.renderExtent.width;
        row.probeTrace=output.probeTraceEncoded;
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

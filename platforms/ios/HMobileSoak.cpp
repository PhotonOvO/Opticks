#define SDL_MAIN_USE_CALLBACKS 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include "Probe.h"
#include "../../src/render/gpu_scene/SceneCandidate.h"
#include "../../src/render/renderer/RendererFactory.h"
#include "../../src/render/view/SceneViewResolver.h"
#include "../../src/scene/SceneAssetBuilder.h"
#include "../../src/rhi/RHISurface.h"
#include "../../src/rhi/RHICommandBuffer.h"
#include "../../src/rhi/metal/MetalPresentationObserver.h"
#include <glm/gtc/matrix_transform.hpp>
#include <chrono>
#include <cmath>
#include <deque>
#include <fstream>
#include <iomanip>
#include <stdexcept>
#include <string_view>

namespace
{
using namespace demo;
using Clock = std::chrono::steady_clock;

struct Row
{
    std::shared_ptr<soak::Presentation> stamp = std::make_shared<soak::Presentation>();
    int thermal{}, tier{};
    double memory{}, cpu{}, gpu{};
    uint64_t serial{};
    uint32_t renderWidth{}, renderHeight{}, displayWidth{}, displayHeight{};
    uint32_t builds{}, refits{};
    uint64_t bytes{};
    bool probeTrace{}, resolved{};
};

thread_local Row* current{};
bool observe(void* drawable)
{
    soak::present(drawable, current->stamp);
    return true;
}

struct ObserveFrame
{
    explicit ObserveFrame(Row& row)
    {
        current = &row;
        rhi::metal::presentObserver = observe;
    }
    ~ObserveFrame()
    {
        rhi::metal::presentObserver = nullptr;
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
    uint64_t rtRevision{};
    glm::vec3 center{};
    float radius{};
    int width{}, height{}, thermal{};
    double memory{}, first{}, last{}, windowStart{}, gpuSum{};
    unsigned frames{}, samples{};
    uint64_t serial{};
    HMobilePerformance policy;
    std::deque<Row> pending;
    std::ofstream csv;
    Clock::time_point start, previous;
    bool finished{};
    bool metalFX=HMOBILE_METALFX, dynamic=HMOBILE_DYNAMIC;
    float ceiling=HMOBILE_SCALE;

    ~Run()
    {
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
            if (arg=="--taa") { metalFX=false; dynamic=false; }
            if (arg=="--metalfx") { metalFX=true; dynamic=false; }
            if (arg=="--adaptive") { metalFX=true; dynamic=true; }
        }
        if (!session) throw std::runtime_error(session.diagnostic);
        window = SDL_CreateWindow("HMobile 60", 1280, 720,
            SDL_WINDOW_FULLSCREEN | SDL_WINDOW_METAL | SDL_WINDOW_HIGH_PIXEL_DENSITY);
        if (!window || !SDL_GetWindowSizeInPixels(window, &width, &height) || width<=0 || height<=0)
            throw std::runtime_error(SDL_GetError());
        surface = session.surfaceFactory->createSurface();
        if (!surface || !session.renderer->initialize(window, *surface, true)
            || !session.renderer->support().probeGI)
            throw std::runtime_error("Metal HMobile hardware probes unavailable");
        GltfLoader loader;
        GltfModel model;
        const char* base = SDL_GetBasePath();
        if (!base) throw std::runtime_error(SDL_GetError());
        if (!loader.load(std::string(base) + "Scene/" HMOBILE_SCENE, model))
            throw std::runtime_error(loader.getLastError());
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
        options.buildMeshlets = true;
        auto scene = prepareRuntimeScene(SceneAssetBuilder::build(model, options));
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
        csv.open(soak::documents() + "/hmobile.csv");
        csv << "present_s,thermal,tier,footprint_mib,record_ms,profile_serial,gpu_span_ms,"
               "render_width,render_height,display_width,display_height,"
               "tlas_builds,tlas_refits,rt_instance_bytes,motion_node,metalfx,dynamic,"
               "probe_trace,metalfx_written,tile\n"
            << std::fixed << std::setprecision(7);
        thermal = soak::thermal();
        if (thermal >= 3) throw std::runtime_error("Critical thermal state");
        memory = soak::footprintMB();
        policy.sample(thermal,0,0);
        soak::keepAwake(true);
        SDL_Log("HMobile %dx%d scene=%s", width, height, HMOBILE_SCENE);
        start = previous = Clock::now();
    }

    void drain()
    {
        while (!pending.empty())
        {
            const auto& row = pending.front();
            const double t = row.stamp->seconds.load();
            if (t == 0) break;
            if (t <= last) throw std::runtime_error("Dropped or non-monotonic presentation");
            last = t;
            if (!first) first = windowStart = t;
            else ++frames;
            csv << t << ',' << row.thermal << ',' << row.tier << ',' << row.memory << ','
                << row.cpu << ',' << row.serial << ',' << row.gpu << ','
                << row.renderWidth << ',' << row.renderHeight << ','
                << row.displayWidth << ',' << row.displayHeight << ','
                << row.builds << ',' << row.refits << ',' << row.bytes << ','
                << HMOBILE_MOTION_NODE << ',' << metalFX << ',' << dynamic << ','
                << row.probeTrace << ',' << row.resolved << ','
#ifdef HMOBILE_APPLE_TILE
                << 1
#else
                << 0
#endif
                << '\n';
            if (row.gpu > 0) { gpuSum += row.gpu; ++samples; }
            pending.pop_front();
            if (t-windowStart >= 1.)
            {
                thermal = soak::thermal();
                memory = soak::footprintMB();
                policy.sample(thermal, frames/(t-windowStart), samples ? gpuSum/samples : 0.);
                csv.flush();
                windowStart = t;
                samples = frames = 0;
                gpuSum = 0;
            }
            if (thermal >= 3) throw std::runtime_error("Critical thermal state");
            if (t-first >= 3600.)
            {
                csv.close();
                SDL_Log("HMobile 3600 seconds complete. Export Documents/hmobile.csv");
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
        drain();
        if (finished) return;
        const auto now = Clock::now();
        const float t = std::chrono::duration<float>(now-start).count();
        const float a = t*0.105f;
        const glm::vec3 eye = center + radius * glm::vec3(0.62f*std::sin(a),
            0.14f+0.08f*std::sin(2*a),0.62f*std::cos(a));
        auto proj = glm::perspectiveRH_NO(glm::radians(60.f),float(width)/height,
                                         radius*0.0001f,radius*10.f);
        for (int i=0;i<4;++i) proj[i][2]=(proj[i][3]-proj[i][2])*0.5f;
        shaderio::CameraUniforms camera{};
        populateCameraUniforms(glm::lookAtRH(eye,center,glm::vec3(0,1,0)),proj,eye,camera);
        RenderParams params{};
        params.viewportSize={uint32_t(width),uint32_t(height)};
        params.cameraUniforms=&camera;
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
        params.sceneLights=asset.lights;
        params.sceneLightSceneNodes=asset.nodes;
        params.timeSeconds=t;
        params.deltaTime=std::chrono::duration<float>(now-previous).count();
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
        config.sustainedTier=policy.tier();
        config.metalFX=metalFX;
        config.dynamicResolution=dynamic;
        settings.pipeline=config;
        auto& row=pending.emplace_back();
        row.thermal=thermal;
        row.memory=memory;
        row.tier=int(policy.tier());
        RenderOutput output{};
        const auto begin=Clock::now();
        {
            ObserveFrame scope(row);
            session.renderer->record({&params,&settings},output);
        }
        row.cpu=std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
        if (!output.recorded || output.usedRasterFallback)
            throw std::runtime_error(output.diagnostic ? output.diagnostic : "Frame failed");
        const auto gi=session.giDebug->getDDGIConfig();
        if (!gi.enabled || !gi.usesHardwareProbes())
            throw std::runtime_error("Hardware DDGI was disabled");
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
        row.renderHeight=output.renderExtent.height;
        const auto display=session.displayControl->getDisplayExtent();
        row.displayWidth=display.width;
        row.displayHeight=display.height;
        const auto data=session.telemetry->getRuntimeProfileSnapshot();
        if (data.gpuValid && data.identity.executionSerial != serial)
        {
            row.serial=serial=data.identity.executionSerial;
            row.gpu=data.gpuSpanMs;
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

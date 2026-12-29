#include "../render/diagnostics/FrontierTimeline.h"
#include "../render/gpu_scene/SceneCandidate.h"
#include "RenderHost.h"
#include "FrontierResidency.h"
#include "FrontierVirtualTexture.h"
#include "FrontierGeometryScene.h"
#ifdef DEMO_FRONTIER_VB2
#include "FrontierStream.h"
#include "FrontierSkinning.h"
#include "FrontierMemory.h"
#include "FrontierTextureStream.h"
#endif
#include "../render/diagnostics/RenderTelemetry.h"
#include <json.hpp>
#ifdef DEMO_HAS_METAL4
#include <Foundation/Foundation.hpp>
#endif
#include <chrono>
#include "../render/view/Camera.h"
#include "../render/renderer/RendererManager.h"
#include "../render/view/SceneViewResolver.h"
#include "../render/pipelines/IntroHybridPipeline.h"
#include "../loader/GltfLoader.h"
#include "../scene/SceneAssetBuilder.h"
#include "../scene/RuntimeSceneUpdate.h"
#include "../rhi/RHICommandBuffer.h"
#include "../rhi/RHIDevice.h"
#include "../rhi/RHIFactory.h"
#include "../rhi/RHISurface.h"
#include <stb_image.h>
#include <glm/gtc/type_ptr.hpp>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <map>
#include <thread>
#include <mutex>
#include <cstring>
#if defined(__APPLE__)
#include <mach/mach.h>
#elif defined(_WIN32)
#include <windows.h>
#include <psapi.h>
#endif

namespace demo::host {
static uint64_t residentBytes() noexcept
{
#if defined(__APPLE__)
  mach_task_basic_info_data_t info{};
  mach_msg_type_number_t count=MACH_TASK_BASIC_INFO_COUNT;
  if(task_info(mach_task_self(),MACH_TASK_BASIC_INFO,reinterpret_cast<task_info_t>(&info),&count)==KERN_SUCCESS)
    return info.resident_size;
#elif defined(_WIN32)
  PROCESS_MEMORY_COUNTERS info{};
  if(GetProcessMemoryInfo(GetCurrentProcess(),&info,sizeof(info))) return info.WorkingSetSize;
#endif
  return 0;
}
namespace {
// Keep a histogram in microseconds so long soaks need no per-frame trace.
struct GpuDistribution {
  std::map<uint64_t,uint64_t> histogram;
  uint64_t count{};
  void add(double ms) {
    ++histogram[uint64_t(std::llround(ms * 1000.0))];
    ++count;
  }
  double percentile(unsigned percent) const {
    uint64_t rank=(count*percent+99)/100;
    for(auto [us,n]:histogram){
      if(rank<=n) return double(us)/1000.0;
      rank-=n;
    }
    return 0;
  }
  nlohmann::json json() const {
    if(!count) return nullptr;
    return {{"samples",count},{"p50",percentile(50)},{"p95",percentile(95)},{"p99",percentile(99)}};
  }
};

struct BenchmarkTimings {
  rhi::SubmissionToken first{};
  uint64_t latestSerial{};
  GpuDistribution span;
  std::map<std::string,GpuDistribution> passes;
  void collect(const RuntimeProfileSnapshot& profile) {
    // Slots are read after retirement. Exclude late warm-up results and never
    // double count a snapshot if GPU queries were temporarily unavailable.
    const auto& id=profile.identity;
    if(!profile.gpuValid || !id.submission.isValid() || id.submission.queue!=first.queue ||
       id.submission.value<first.value || id.executionSerial<=latestSerial ||
       !(profile.gpuSpanMs>0) || !std::isfinite(profile.gpuSpanMs)) return;
    latestSerial=id.executionSerial;
    span.add(profile.gpuSpanMs);
    for(size_t i=0;i<profile.passNames.size();++i){
      if(RenderTelemetry::available(profile,i))
        passes[std::to_string(i)+" "+profile.passNames[i]].add(profile.gpuPassDurationsMs[i]);
    }
  }
};
}

struct Image {
  std::vector<uint8_t> rgba;
  int revision{};
};

void decode(RenderScene& input)
{
  for(size_t i = 0; i < input.paths.size(); ++i)
  {
    auto& image = input.model.images.at(i);
    std::vector<uint8_t> bytes;
    if(auto it = input.packed.find(int(i)); it != input.packed.end())
      bytes = std::move(it->second);
    else
    {
      std::ifstream file(std::filesystem::u8path(input.paths[i]), std::ios::binary | std::ios::ate);
      if(!file || file.tellg() <= 0 || file.tellg() > INT_MAX)
        throw std::runtime_error("Cannot open image: " + input.paths[i]);
      bytes.resize(static_cast<size_t>(file.tellg()));
      file.seekg(0);
      if(!file.read(reinterpret_cast<char*>(bytes.data()), bytes.size()))
        throw std::runtime_error("Incomplete image");
    }
    int channels{};
    std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> data(
        stbi_load_from_memory(bytes.data(), int(bytes.size()), &image.width, &image.height, &channels, 4),
        stbi_image_free);
    if(!data) throw std::runtime_error("Cannot decode image: " + input.paths[i]);
    image.channels = 4;
    image.pixels.assign(data.get(), data.get() + size_t(image.width)*image.height*4);
  }
}

// A single producer owns staging. The worker alone owns the renderer and RHI.
struct RenderHost::Worker {
public:
  uint32_t width, height;
  std::string metrics{"{}"};
  std::mutex mutex;
  std::condition_variable wake;
  Frame pending;
  Image published;
  bool stop{};
  std::string error;
  const WindowPlayback* playback{};
  std::thread worker;

  Worker(int w, int h) : width(w), height(h), worker([this]{ run(); }) {}
  Worker(int w, int h, const WindowPlayback& window) : width(w), height(h), playback(&window) {}
  ~Worker()
  {
    if(!worker.joinable()) return;
    {
      std::lock_guard lock(mutex);
      stop = true;
    }
    wake.notify_one();
    worker.join();
  }

  void submit(Frame& staging)
  {
    Frame retired;
    {
      std::lock_guard lock(mutex);
      if(!staging.scene)
      {
        staging.restartReference |= pending.restartReference;
        staging.scene = std::move(pending.scene);
        staging.nodes.merge(pending.nodes);
        staging.deformations.merge(pending.deformations);
        staging.materials.merge(pending.materials);
        staging.lights.merge(pending.lights);
      }
      retired = std::move(pending);
      pending = std::exchange(staging, Frame{});
    }
    wake.notify_one();
  }

  Frame next()
  {
    if(playback) {
      auto frame=playback->next();
      if(frame.revision) {
        frame.settings.validate();
        if(!frame.settings.hybrid() || frame.benchmarkSeconds || !frame.linearOutput.empty() ||
           frame.viewportWidth || frame.viewportHeight)
          throw std::invalid_argument("Native presentation requires a fixed-size HybridRT window");
      }
      return frame;
    }
    std::unique_lock lock(mutex);
    wake.wait(lock, [&]{ return stop || pending.revision; });
    if(stop) return {};
    return std::exchange(pending, Frame{});
  }

  void run() noexcept
  {
    try
    {
      uint64_t sceneUploads=0;
      uint64_t modeSwitches=0;
      Frame request = next();
      while(request.revision)
      {
        if(!request.scene) throw std::runtime_error("Missing scene");
        decode(*request.scene);
        demo::SceneAssetBuilder::BuildOptions options;
        auto geometry=std::move(request.scene->geometry);
        // Full residency must retain the source VB tie order. Drawing the
        // same faces as whole objects can pick a different coplanar hit.
        options.buildMeshlets = !geometry || !geometry->rootsOnly;
        auto source=demo::SceneAssetBuilder::build(request.scene->model, options);
        // SceneAssetBuilder appends a synthetic slot for primitives
        // without a material. An explicitly declared {} is a real glTF
        // material and must always retain its metallic-roughness defaults.
        const auto missingSlot=request.scene->model.materials.size();
        const bool hasUnassigned=source.materials.size()>missingSlot;
        const auto blenderFallback=[hasUnassigned](const RenderSettings& settings){
          return hasUnassigned && settings.hybrid() && settings[Parameter::cyclesLights];
        };
        const bool streaming=geometry && geometry->streaming;
        if(streaming)geometry->clusters(source);
#ifdef DEMO_FRONTIER_VB2
        FrontierSkinning skins;
        if(streaming)skins.bind(*geometry,request.scene->model);
#endif
        auto scene = demo::prepareRuntimeScene(std::move(source));
        request.scene.reset();
        auto& asset = scene.asset;
        FrontierResidency pages;
        do
        {
#ifdef DEMO_HAS_METAL4
        // This worker runs on std::thread. It has no AppKit event loop
        // draining autoreleased descriptors and command encoders.
        auto sessionPool=NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
#endif
        const auto resident=request.settings;
        if(hasUnassigned){
          // Match the shader Blender binds when no material slot exists.
          // Never write back into the glTF model or an authored material.
          auto& fallback=asset.materials.at(missingSlot);
          const bool principled=blenderFallback(resident);
          fallback.baseColorFactor=principled ? glm::vec4(.8f,.8f,.8f,1.f) : glm::vec4(1.f);
          fallback.metallicFactor=principled ? 0.f : 1.f;
          fallback.roughnessFactor=principled ? .5f : 1.f;
          auto& upload=scene.plan.materials.at(missingSlot);
          if(upload.materialIndex!=missingSlot)throw std::logic_error("Unassigned material slot mismatch");
          upload.baseColorFactor=fallback.baseColorFactor;
          upload.metallicFactor=fallback.metallicFactor;
          upload.roughnessFactor=fallback.roughnessFactor;
        }
        const auto type=resident.type();
        const auto backend=backendFor(type,rhi::defaultBackend());
        demo::SceneUploadResult binding;
        std::unique_ptr<rhi::Surface> surface;
        RendererManager manager;
        if(playback) {
          surface=rhi::createSurface(backend);
          if(!surface || !surface->enablePresentationTiming())
            throw std::runtime_error("Display timestamps unavailable on this backend");
          manager.addWindow(type,backend,resident.residentScreen(),playback->window,*surface,true);
        } else
          manager.addHeadless(type,backend,resident.residentScreen(),{width,height},rhi::TextureFormat::rgba8Unorm);
        const auto& session=manager.active();
        FrontierVirtualTexture vt;
#ifdef DEMO_FRONTIER_VB2
        uint64_t sourceTextureBytes=0;
        for(const auto& t:asset.textures)if(t.payloadSize) {
          sourceTextureBytes+=t.payloadSize;
          if(!t.isKtx2)for(auto w=t.width,h=t.height;w>1 || h>1;) {
            w=std::max(1u,w/2);h=std::max(1u,h/2);
            sourceTextureBytes+=4ull*w*h;
          }
        }
#endif
        const bool virtualImages=resident[Parameter::vtStream];
        const auto textureBudget=uint64_t(resident[Parameter::textureBudget]*1048576.);
        {
          if(geometry && (type!=RendererType::frontier || (!streaming && resident[Parameter::lodPixels]) ||
                          resident[Parameter::proxyPixels]))
            throw std::invalid_argument("Paged geometry requires Frontier without legacy object-level cuts");
          pages.select(asset,streaming?0:resident[Parameter::lodPixels],resident[Parameter::proxyPixels],
              virtualImages?0:textureBudget,bool(resident[Parameter::texturePages]),request.view,request.projection,height,virtualImages);
          if(virtualImages) {
            auto* gpu=session.sceneUpload->frontierDevice();
            const auto storage=int(resident[Parameter::vtStorage]);
            const bool capable=gpu && gpu->supportsSparseRGBA8() && FrontierVirtualTexture::canPlace(asset);
            if(storage==2 && !capable)throw std::runtime_error("Sparse RGBA8 placement unavailable for this device or scene");
            vt.prepare(asset,textureBudget,capable && (storage==2 || (!storage && textureBudget)));
          }
          if(pages.active)scene=demo::prepareRuntimeScene(std::move(asset));
          if(virtualImages)vt.apply(scene.plan);
          if(geometry)geometry->bind(asset,scene.plan);
        }
#ifdef DEMO_FRONTIER_VB2
        std::unique_ptr<FrontierMemory> memory;
        if((streaming || virtualImages) && session.sceneUpload->frontierDevice())
          memory=std::make_unique<FrontierMemory>(*session.sceneUpload->frontierDevice());
#endif
        demo::frontier_trace::Timeline timeline;
        demo::frontier_trace::Binding trace(timeline,type==RendererType::frontier);
        session.sceneUpload->executeUploadCommand([&](demo::rhi::CommandBuffer& cmd){
          // The upload packs tagged workflows into DrawUniforms and RTInstance.
          // The host material model stays ordinary metallic-roughness for edits.
          if(pages.residentPages)for(auto& mat:asset.materials)
            if(mat.baseColorTexture>=0 && pages.layouts.at(mat.baseColorTexture))
              mat.materialWorkflow=int(pages.layouts[mat.baseColorTexture]);
          scene.plan.generateMaterialMips = type==RendererType::frontier;
          binding = session.sceneUpload->commitSceneUploadPlan(asset, scene.plan, cmd);
          if(pages.residentPages)for(auto& mat:asset.materials)
            if(mat.materialWorkflow&0x400000)mat.materialWorkflow=0;
        });
        session.sceneUpload->waitForIdle();
        if(geometry && (geometry->copies!=binding.meshCopyCount ||
                        geometry->transferBytes!=binding.meshUploadBytes))
          throw std::runtime_error("Incomplete geometry page submission");
        if(type!=RendererType::hmobile) session.giDebug->setDDGIEnabled(false);
        ++sceneUploads;
#ifdef DEMO_FRONTIER_VB2
        std::unique_ptr<FrontierStream> stream;
        if(streaming) {
          if(!session.sceneUpload->frontierDevice() || !session.sceneUpload->frontierBinding())
            throw std::runtime_error("Missing streaming scene interface");
          skins.reset();
          if(!skins.empty()) {
            for(size_t i=0;i<asset.nodes.size();++i)
              asset.nodes[i].worldTransform=scene.plan.transforms.worldTransforms.at(i);
          }
          stream=std::make_unique<FrontierStream>(*session.sceneUpload,
            std::shared_ptr<const FrontierGeometry>(geometry,&geometry->archive),
            uint64_t(resident[Parameter::geometryBudget]*1048576.));
        }
        std::unique_ptr<FrontierTextureStream> textures;
        if(vt.enabled())textures=std::make_unique<FrontierTextureStream>(*session.sceneUpload,vt,
            stream?&stream->pagePool():nullptr);
        FrontierQuota quota;
        FrontierQuota::Usage current;
        FrontierMemory::Snapshot allocations;
        auto measure=[&] {
          allocations=memory->sample();
          current={};
          if(stream)stream->usage(current,uint64_t(request.settings[Parameter::blasBudget]*1048576.));
          if(textures)current.texture=textures->usage();
          else {
            auto bytes=allocations.groups[FrontierMemory::texture].physical;
            current.texture={bytes,bytes,bytes,sourceTextureBytes};
          }
          if(!stream) {
            auto bytes=allocations.groups[FrontierMemory::blas].requested;
            current.blas={bytes,bytes,bytes,bytes};
          }
        };
        if(memory)measure();
#else
        if(virtualImages)throw std::runtime_error("Virtual textures require a Frontier-capable backend");
        if(streaming)throw std::runtime_error("Streaming requires a Frontier-capable backend");
#endif
        // Keep the last pose actually consumed by this worker. Pending UI
        // revisions may be coalesced and must never become motion history.
        std::map<int,EvaluatedMesh> submittedMeshes;
        std::vector<int> settleMeshes;
        int warmup = 3;
        int activeMode = -1;
        Image back;
        do
        {
#ifdef DEMO_HAS_METAL4
          auto requestPool=NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
#endif
          if(request.viewportWidth || request.viewportHeight){
            if(request.viewportWidth<16 || request.viewportWidth>4096 ||
               request.viewportHeight<16 || request.viewportHeight>4096)
              throw std::runtime_error("Invalid requested viewport");
            width=request.viewportWidth;
            height=request.viewportHeight;
          }
          const auto& settings=request.settings;
          const int mode=settings.reference()?2:settings.hybrid()?1:0;
          const bool entering=activeMode!=mode;
          if(entering)
          {
            if(settings.reference() && !session.renderer->support().reference)
              throw std::runtime_error("PathTracing requires ray query and the reference shader");
            session.referenceControl->setIntroSchedule(demo::introBuildSchedule({
              .mode=settings.reference()?demo::IntroMode::Reference:demo::IntroMode::Realtime,
              .step=demo::kIntroFallbackStep,
              .rayTracingAvailable=session.giDebug->supportsRayQueryInCompute(), .desktopTarget=true}));
            if(activeMode>=0) ++modeSwitches;
            activeMode=mode;
            warmup=3;
          }
          if(settings.reference())
          {
            session.referenceControl->setReferenceSampling(uint32_t(request.settings[Parameter::seed]),
                                                           uint32_t(request.settings[Parameter::block]),
                                                           uint32_t(request.settings[Parameter::aov]), request.restartReference || entering);
            session.referenceControl->setIntroReferenceTargetSamples(uint32_t(request.settings[Parameter::samples]));
            session.referenceControl->setIntroReferenceMaxBounces(uint32_t(request.settings[Parameter::bounces]));
          }
          const auto started=std::chrono::steady_clock::now();
          std::vector<demo::RuntimeNodeUpdate> nodes;
          std::vector<demo::RuntimeMaterialUpdate> materials;
          for(auto& [id,n] : request.nodes)
          {
            n.runtimeIdentity = asset.nodes.at(id).runtimeIdentity;
            nodes.push_back(n);
          }
          for(auto& [id,m] : request.materials) materials.push_back(m);
          std::vector<RuntimeDeformation> deformations;
          for(auto id:settleMeshes){
            if(request.deformations.contains(id))continue;
            const auto& mesh=submittedMeshes.at(id);
            deformations.push_back({uint32_t(id),mesh.positions,mesh.normals,mesh.positions,true});
          }
          for(auto& [id,mesh]:request.deformations){
            const auto old=submittedMeshes.find(id);
            std::span<const float> previous;
            if(old!=submittedMeshes.end())previous=old->second.positions;
            deformations.push_back({uint32_t(id),mesh.positions,mesh.normals,previous});
          }
          uint32_t skinUpdates=0;
#ifdef DEMO_FRONTIER_VB2
          if(stream) {
            bool edited=!nodes.empty() || !materials.empty();
            if(edited) {
              session.sceneUpload->waitForRuntimeSceneReaders();
              if(auto reason=session.sceneUpload->updateRuntimeScene(asset,binding,{nodes,materials,{},{},true}))
                throw std::runtime_error(reason);
            }
            skinUpdates=skins.evaluate(asset,deformations);
            if(edited || !deformations.empty()) {
              if(!edited)session.sceneUpload->waitForRuntimeSceneReaders();
              stream->edit(deformations);
              session.referenceControl->resetIntroReferenceAccumulation();
            }
          } else
#endif
          if(!nodes.empty() || !materials.empty() || !deformations.empty()) {
            if(deformations.empty())session.sceneUpload->waitForRuntimeSceneReaders();
            if(auto reason=session.sceneUpload->updateRuntimeScene(asset,binding,{nodes,materials,{},deformations}))
              throw std::runtime_error(reason);
          }
          settleMeshes.clear();
          for(auto& [id,mesh]:request.deformations){
            submittedMeshes[id]=std::move(mesh);
            settleMeshes.push_back(id);
          }
          for(auto& light : asset.lights)
            if(auto it = request.lights.find(light.nodeIndex); it != request.lights.end())
              light = it->second;

          shaderio::CameraUniforms camera{};
          auto proj = request.projection;
          for(int i=0;i<4;++i)
          {
            if(backend==rhi::BackendType::vulkan) proj[i][1] *= -1;
            proj[i][2] = (proj[i][3]-proj[i][2])*0.5f;
          }
          demo::populateCameraUniforms(request.view,proj,glm::vec3(glm::inverse(request.view)[3]),camera);
          demo::RenderParams params{};
          params.viewportSize={width,height};
          params.deltaTime=1.f/60;
          params.timeSeconds=request.time;
          params.cameraCutSerial=request.cameraCutSerial;
          params.renderUi=false;
          params.cameraUniforms=&camera;
          params.sceneLights=asset.lights;
          // Blender imports KHR punctual lights without the glTF range window.
          // Use a request-local copy so toggling this never modifies the asset.
          decltype(asset.lights) unboundedLights;
          if(settings[Parameter::cyclesLights])
          {
            unboundedLights=asset.lights;
            for(auto& light : unboundedLights)
            {
              if(light.intensityInCandela)
              {
                light.intensity/=683.f; // cd to W/sr, matching glTF SPEC import
                light.intensityInCandela=false;
              }
              light.range=std::numeric_limits<float>::max();
            }
            params.sceneLights=unboundedLights;
          }
          params.sceneLightSceneNodes=asset.nodes;
          const bool previewSun=asset.lights.empty() && settings[Parameter::previewSun];
          if(previewSun)
          {
            params.lightSettings.direction=glm::normalize(glm::vec3(0.23f,-1.f,-0.12f));
            params.lightSettings.color=glm::vec3(5.f,4.7f,4.25f);
            params.lightSettings.ambient=glm::vec3(0.08f,0.09f,0.11f);
          }
          else if(!demo::applyPrimarySceneDirectionalLight(asset.lights, asset.nodes,
                std::span<const demo::GltfNodeData>{}, params.lightSettings))
            params.lightSettings.color=glm::vec3(0);
          auto overrides=settings.apply(params);
          if(playback) params.debugOptions.frameGeneration=playback->interpolate;
          const auto& support=session.renderer->support();
          auto* rt=std::get_if<HMobileSettings>(&overrides.pipeline);
          if(rt && request.interactiveViewport)
          {
            rt->rtgi=rt->rtgi.value_or(false) && support.rtgi;
            rt->reflections=rt->reflections.value_or(false) && *rt->rtgi && support.reflections;
            rt->rayTracedAO=rt->rayTracedAO.value_or(false) && support.rayTracedAO;
            rt->directLighting=rt->directLighting.value_or(false) && support.directLighting;
          }
          const bool useRays=rt && (rt->rtgi.value_or(false) || rt->rayTracedAO.value_or(false)
                                    || rt->directLighting.value_or(false));
          if(auto reason=validateSettings(overrides,support))
            throw std::runtime_error(reason);
          const bool probes=rt && rt->probeGI.value_or(false) && support.probeGI && !useRays;
          // The Viewer only reads one image. Blender continues refining after
          // presentation and should not wait for the full grid on its first frame.
          const bool multiBounce = probes && rt->probeMultiBounce.value_or(true);
          if(probes && warmup>1 && !request.interactiveViewport)
            warmup=multiBounce ? 30 : 16;
          const bool frontierRaster=type==RendererType::frontier && !settings.reference() && !settings.hybrid();
          if(frontierRaster && !request.interactiveViewport && warmup>1)
            warmup=int(settings[Parameter::rasterFrames]);
          const uint32_t target = settings.reference()?uint32_t(request.settings[Parameter::samples]):0;
          const int hybridFrames=request.interactiveViewport ? 8 : int(settings[Parameter::rayFrames]);
          const int limit = playback?1:settings.reference()?int(target):(settings.hybrid() && warmup>1 ? hybridFrames : warmup);
          uint32_t tvb2Triangles = 0;
          rhi::Extent2D renderSize{};
          const char* denoiser = "none";
          bool frontierVisibility = false, computeAtlas = false, asyncVisibility = false;
          auto recordFrame=[&](demo::RenderOutput& result){
#ifdef DEMO_HAS_METAL4
            // One request may contain thousands of frames. Ownership of
            // GPU resources is tied to submission tokens, not this pool.
            auto framePool=NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
#endif
#ifdef DEMO_FRONTIER_VB2
            // Freeze both mappings for the entire reference estimate.
            bool publish=true;
            if(settings.reference()) {
              const auto state=session.referenceControl->getIntroReferenceState();
              publish=state.output || !state.accumulatedSamples || state.converged() || state.restartedThisFrame;
            }
            uint64_t blasBudget=uint64_t(settings[Parameter::blasBudget]*1048576.);
            if(memory) {
              auto requested=uint64_t(settings[Parameter::residentBudget]*1048576.);
              auto limits=quota.plan(requested,current,allocations);
              if(textures)textures->budget(limits.texture);
              if(stream)stream->budget(limits);
              if(limits.blas && (!blasBudget || limits.blas<blasBudget))blasBudget=limits.blas;
            }
            bool revised=textures && textures->begin(publish);
            if(stream){
              auto version=stream->version();
              params.debugOptions.frontierLodPixels=0; // Object-level LOD is superseded by the cluster cut.
              params.debugOptions.frontierInvalidTiles=stream->begin(camera,width,height,
                  settings[Parameter::lodPixels],settings[Parameter::lodTransition],request.cameraCutSerial,
                  settings.hybrid() || settings.reference(),publish,blasBudget);
              params.sceneProducer=stream->producer();
              revised|=stream->version()!=version;
            }
            if(revised && settings.reference())session.referenceControl->resetIntroReferenceAccumulation();
#endif
            session.renderer->record({&params,&overrides},result);
#ifdef DEMO_FRONTIER_VB2
            if(textures && result.submission.isValid())textures->submitted(result.submission,
                !settings.reference() || session.referenceControl->getIntroReferenceState().tracedThisFrame);
            if(stream && result.submission.isValid())stream->submitted(result.submission);
            if(memory && result.submission.isValid()) {
              measure();
              quota.record(current,allocations);
            }
#endif
          };
          bool reconstruction = false;
          int rasterHistoryFrames = 0;
          bool superseded=false;
          for(int i=0;i<limit;++i)
          {
            demo::RenderOutput output{};
            try { recordFrame(output); }
            catch (const std::exception& ex) { std::fprintf(stderr,"[RenderHost] record failed %s\n",ex.what()); throw; }
            tvb2Triangles = output.tvb2Triangles;
            renderSize=output.renderExtent;
            denoiser = output.denoiser;
            frontierVisibility = output.frontierVisibilityRecorded;
            computeAtlas = output.computeAtlas;
            asyncVisibility = output.asyncVisibility;
            reconstruction = output.frontierReconstruction;
            rasterHistoryFrames += output.frontierHistoryWritten;
            if(!output.recorded) throw std::runtime_error(output.diagnostic && *output.diagnostic ? output.diagnostic : "Record failed");
            if(!output.contentValid || !output.submission.isValid() || output.color.isNull()
               || output.outputExtent.width != width || output.outputExtent.height != height)
              throw std::runtime_error("Invalid viewport frame output");
            if(settings.reference())
            {
              const auto state=session.referenceControl->getIntroReferenceState();
              if(state.output || state.converged() || (request.progressive && request.linearOutput.empty())) break;
              if(i+1==limit) throw std::runtime_error("PathTracing failed to reach the requested SPP");
              std::lock_guard lock(mutex);
              if(stop) return;
              if(pending.revision) { superseded=true; break; }
            }
          }
          if(superseded) { request=next(); continue; }
          nlohmann::json benchmark;
          if(request.benchmarkSeconds){
            using Clock=std::chrono::steady_clock;
            session.sceneUpload->waitForIdle();
            auto start=Clock::now(), previous=start;
            uint64_t frames=0;
            double seconds=0, slowest=1e9;
            const std::string filterName=denoiser;
            auto* gpu=session.sceneUpload->frontierDevice();
            uint64_t peakDevice=0, peakResident=0, worstRecordFrame=0;
            double worstRecordMs=0;
            nlohmann::json blocks=nlohmann::json::array();
            BenchmarkTimings timings;
            do {
              constexpr unsigned count=120;
              for(unsigned j=0;j<count;++j){
                demo::RenderOutput result{};
                const auto before=Clock::now();
                recordFrame(result);
                const double recordMs=std::chrono::duration<double,std::milli>(Clock::now()-before).count();
                if(recordMs>worstRecordMs) {
                  worstRecordFrame=frames+j+1;
                  worstRecordMs=recordMs;
                }
                if(!result.recorded || !result.contentValid || !result.submission.isValid()
                    || result.frontierVisibilityRecorded!=frontierVisibility
                    || result.asyncVisibility!=asyncVisibility || result.computeAtlas!=computeAtlas
                    || result.frontierReconstruction!=reconstruction || filterName!=result.denoiser)
                  throw std::runtime_error("Invalid frame or render path change during benchmark");
                if(!timings.first.isValid()) timings.first=result.submission;
                if(session.telemetry) timings.collect(session.telemetry->getRuntimeProfileSnapshot());
              }
              session.sceneUpload->waitForIdle();
              const auto now=Clock::now();
              seconds=std::chrono::duration<double>(now-start).count();
              const auto fps=count/std::chrono::duration<double>(now-previous).count();
              previous=now;
              frames+=count;
              slowest=std::min(slowest,fps);
              blocks.push_back(fps);
              const auto resident=residentBytes();
              const auto allocated=gpu?gpu->currentAllocatedBytes():0;
              peakResident=std::max(peakResident,resident);
              peakDevice=std::max(peakDevice,allocated);
              std::fprintf(stderr,"[FrontierBench] frames=%llu elapsed=%.3f fps=%.2f mean=%.2f min=%.2f resident_bytes=%llu device_bytes=%llu worst_record_ms=%.5f worst_record_frame=%llu\n",
                           static_cast<unsigned long long>(frames),seconds,fps,frames/seconds,slowest,
                           static_cast<unsigned long long>(resident),static_cast<unsigned long long>(allocated),
                           worstRecordMs,static_cast<unsigned long long>(worstRecordFrame));
              std::fflush(stderr);
              std::lock_guard guard(mutex);
              if(stop) return;
            } while(seconds<request.benchmarkSeconds);
            benchmark={{"frames",frames},{"seconds",seconds},{"fps",frames/seconds},
                       {"warmup",limit},{"worst_record_ms",worstRecordMs},{"worst_record_frame",worstRecordFrame},
                       {"peak_block_resident_bytes",peakResident},{"peak_block_device_bytes",peakDevice},
                       {"min_block_fps",slowest},{"fps_per_120_frames",std::move(blocks)},
                       {"gpu_span_ms",timings.span.json()},{"gpu_pass_ms",nlohmann::json::object()}};
            for(const auto& [name,pass]:timings.passes)
              benchmark["gpu_pass_ms"][name]=pass.json();
          }
          // Host exports and backbuffer readbacks are not part of the next frame.
          const auto recordedFrames=demo::frontier_trace::nextFrame();
          demo::frontier_trace::Binding suspendTrace(timeline,false);
          if(!request.linearOutput.empty() &&
             !session.debugResources->exportResource(DebugResource::outputHdr,request.linearOutput.c_str()))
            throw std::runtime_error("Linear HDR export failed");
          warmup=1;
          if(!playback) {
            back.rgba.resize(size_t(width)*height*4);
            if(!session.debugResources->readOutput(back.rgba)) throw std::runtime_error("Viewport readback failed");
            back.revision=request.revision;
          }
          const auto elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started);
          const auto probeState = probes ? session.giDebug->getFlaxGIDebugSnapshot() : FlaxGIDebugSnapshot{};
          auto stats=nlohmann::json{
            {"benchmark",std::move(benchmark)},
            {"timeline_frame",recordedFrames?int64_t(recordedFrames-1):-1},
            {"vg_lod_px",settings[Parameter::lodPixels]},{"vg_rt_px",settings[Parameter::proxyPixels]},
            {"vt_pages",bool(settings[Parameter::texturePages])},{"vt_resident",pages.residentPages},
            {"vt_virtual",pages.virtualPages},{"vt_mb",settings[Parameter::textureBudget]},{"lod_bytes",pages.derivedBytes},
#ifdef DEMO_FRONTIER_VB2
            {"vt",textures?textures->metrics():virtualImages?vt.metrics():nlohmann::json(nullptr)},
#endif
            {"geometry_id",geometry?geometry->archive.sourceId():0},
            {"geometry_cut",streaming?"stream":geometry?(geometry->rootsOnly?"roots":"full"):"source"},
#ifdef DEMO_FRONTIER_VB2
            {"stream",stream?stream->metrics(settings.reference()?nullptr:session.telemetry):nlohmann::json(nullptr)},
            {"memory",memory?FrontierMemory::report(allocations):nlohmann::json(nullptr)},
            {"residency",memory?quota.report(current):nlohmann::json(nullptr)},
#endif
            {"geometry_reads",geometry?geometry->readPages:0},
            {"geometry_read_bytes",geometry?geometry->readBytes:0},
            {"geometry_order",geometry?geometry->readSequence:0},
            {"geometry_pages",geometry?geometry->selected:0},
            {"mesh_copies",binding.meshCopyCount},{"mesh_upload_bytes",binding.meshUploadBytes},
            {"vg_clusters",pages.clusters},{"vg_shared_edges",pages.sharedEdges},
            {"proxy_meshes",pages.reducedMeshes},{"resident_base_triangles",pages.triangles},
            {"texture_bytes",asset.texturePayload.size()},{"reduced_textures",pages.reducedTextures},
            {"rt_frames",settings.hybrid()?limit:0},{"raster_frames",frontierRaster?limit:0},
            {"render_width",renderSize.width},{"render_height",renderSize.height},
            {"rt_upscale",bool(settings[Parameter::rayDenoise]) && (bool(settings[Parameter::rayUpscale]) || settings[Parameter::resolutionBudget]>0 || settings[Parameter::frameBudget]>0)},
            {"soft_sun",frontierRaster && bool(settings[Parameter::softSun])},
            {"rt_reconstruction_active",reconstruction},{"raster_history_frames",rasterHistoryFrames},
            {"rt_resolution_ms",settings[Parameter::resolutionBudget]},{"rt_frame_ms",settings[Parameter::frameBudget]},
            {"rt_seed",uint32_t(settings[Parameter::raySeed])},
            {"rt_guiding",bool(settings[Parameter::guiding])},{"rt_wavefront",bool(settings[Parameter::wavefront])},
            {"rt_denoise",bool(settings[Parameter::rayDenoise])},{"rt_cache_slots",uint32_t(settings[Parameter::cacheSlots])},
            {"rt_compact",bool(settings[Parameter::compact])},{"rt_queue_capacity",uint32_t(settings[Parameter::queueCapacity])},
            {"rt_reuse_temporal",bool(settings[Parameter::reuseTime])},{"rt_reuse_spatial",bool(settings[Parameter::reuseSpace])},
            {"rt_reuse_validate",bool(settings[Parameter::reuseValidate])},{"rt_shift",int(settings[Parameter::shiftMapping])},
            {"rt_light_tree",bool(settings[Parameter::lightTree])},{"rt_reuse",int(settings[Parameter::pathReuse])},
            {"vb_materials",frontierVisibility && bool(settings[Parameter::materialBins])},
            {"rt_motion",bool(settings[Parameter::objectMotion])},{"rt_cache",bool(settings[Parameter::worldCache])},
            {"rt_adaptive",bool(settings[Parameter::adaptiveRays])},{"rt_budget_ms",settings[Parameter::rayBudget]},
            {"cycles_lights",bool(settings[Parameter::cyclesLights])},
            {"blender_unassigned_bsdf",blenderFallback(settings)},
            {"cycles_sun_radius",settings[Parameter::cyclesLights] ? demo::DebugPassOptions::cyclesSunRadius : 0.f},
            {"tvb2_requested",bool(settings[Parameter::tvb2])},
            {"compute_atlas",computeAtlas},{"async_visibility",asyncVisibility},
            {"tvb2_triangles",tvb2Triangles},{"tvb2_active",frontierVisibility || tvb2Triangles != 0},
            {"probe_multi_bounce_active",probeState.hardwareTraceEncoded && multiBounce},
            {"probe_gi",support.probeGI},{"probe_rays",probeState.raysPerProbe},
            {"probe_cascades",probeState.cascadeCount},{"probe_dispatch",probeState.hardwareTraceEncoded},
            {"pipeline",rendererName(type)},{"backend",rhi::toString(backend)},
            {"mode",useRays?"HybridRT":probeState.hardwareTraceEncoded?"RT DDGI":settings.modeName()},{"preview_sun_active",previewSun},
            {"denoiser",denoiser},
            {"frontier_aov",int(settings[Parameter::frontierAov])},
            {"hybrid_view",settings.hybrid()?int(request.settings[Parameter::rayView]):0},
            {"aov",settings.reference()?int(request.settings[Parameter::aov]):0},
            {"converged",settings.reference() && session.referenceControl->getIntroReferenceState().converged()},
            {"spp",settings.reference()?session.referenceControl->getIntroReferenceState().accumulatedSamples:0u},
            {"skinned_primitives",skinUpdates},{"deformed_nodes",request.deformations.size()},{"material_edits",request.materials.size()},
            {"light_edits",request.lights.size()},{"camera_cut_serial",request.cameraCutSerial},{"scene_uploads",sceneUploads},{"mode_switches",modeSwitches},
            {"revision",request.revision},{"frame_ms",elapsed.count()},
            {"nodes",asset.nodes.size()},{"primitives",asset.primitives.size()},
            {"materials",asset.materials.size()},{"textures",asset.textures.size()},
            {"width",width},{"height",height},{"ray_query",support.apiRayQuery},{"hybrid_compiled",support.frontierHybrid},
            {"rtgi",settings.hybrid() || support.rtgi},{"reflections",settings.hybrid() || support.reflections},
            {"rtao",support.rayTracedAO},{"direct",settings.hybrid() || support.directLighting}
          }.dump();
          if(playback) playback->report(stats);
          else {
            std::lock_guard lock(mutex);
            if(!pending.revision) {
              metrics=std::move(stats);
              std::swap(published,back);
            }
          }
          request = next();
        } while(request.revision && !request.scene && resident.samePipeline(request.settings) &&
                 blenderFallback(resident)==blenderFallback(request.settings));
        } while(request.revision && !request.scene);
      }
    }
    catch(const std::exception& e)
    {
      std::lock_guard lock(mutex);
      error=e.what();
    }
    catch(...)
    {
      std::lock_guard lock(mutex);
      error="Native renderer failed";
    }
  }
};

RenderHost::RenderHost(int width,int height)
{
  if(width<16 || height<16 || width>4096 || height>4096)
    throw std::invalid_argument("Render dimensions outside [16,4096]");
  worker=std::make_unique<Worker>(width,height);
}
RenderHost::~RenderHost()=default;

void RenderHost::present(int width,int height,const WindowPlayback& playback)
{
  if(width<16 || height<16 || width>4096 || height>4096 || !playback.window ||
     !playback.next || !playback.report)
    throw std::invalid_argument("Invalid native window playback");
  Worker runner(width,height,playback);
  runner.run();
  if(!runner.error.empty()) throw std::runtime_error(runner.error);
}

void RenderHost::submit()
{
  staging.settings.validate();
  worker->submit(staging);
}
std::string RenderHost::statistics() const
{
  std::lock_guard lock(worker->mutex);
  return worker->metrics;
}
int RenderHost::poll(int after,std::span<uint8_t> pixels)
{
  std::lock_guard lock(worker->mutex);
  if(!worker->error.empty()) throw std::runtime_error(worker->error);
  if(worker->published.revision<=after) return 0;
  if(pixels.size()!=worker->published.rgba.size()) throw std::runtime_error("Invalid destination");
  std::memcpy(pixels.data(),worker->published.rgba.data(),pixels.size());
  return worker->published.revision;
}
} // namespace demo::host

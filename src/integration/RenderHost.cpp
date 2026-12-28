#include "../render/gpu_scene/SceneCandidate.h"
#include "RenderHost.h"
#include "FrontierResidency.h"
#include "../render/diagnostics/RenderTelemetry.h"
#include <json.hpp>
#include <chrono>
#include "../render/view/Camera.h"
#include "../render/renderer/RendererManager.h"
#include "../render/view/SceneViewResolver.h"
#include "../render/pipelines/IntroHybridPipeline.h"
#include "../loader/GltfLoader.h"
#include "../scene/SceneAssetBuilder.h"
#include "../scene/RuntimeSceneUpdate.h"
#include "../rhi/RHICommandBuffer.h"
#include <stb_image.h>
#include <glm/gtc/type_ptr.hpp>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <map>
#include <thread>
#include <mutex>
#include <cstring>

namespace demo::host {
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
  std::thread worker;

  Worker(int w, int h) : width(w), height(h), worker([this]{ run(); }) {}
  ~Worker()
  {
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
        options.buildMeshlets = true;
        auto scene = demo::prepareRuntimeScene(demo::SceneAssetBuilder::build(request.scene->model, options));
        request.scene.reset();
        auto& asset = scene.asset;
        FrontierResidency pages;
        do
        {
        const auto resident=request.settings;
        const auto type=resident.type();
        {
          pages.select(asset,resident[Parameter::lodPixels],resident[Parameter::proxyPixels],
              uint64_t(resident[Parameter::textureBudget]*1048576.),bool(resident[Parameter::texturePages]),request.view,request.projection,height);
          if(pages.active)scene=demo::prepareRuntimeScene(std::move(asset));
        }
        const auto backend=backendFor(type,rhi::defaultBackend());
        demo::SceneUploadResult binding;
        RendererManager manager;
        manager.addHeadless(type,backend,resident.residentScreen(),{width,height},rhi::TextureFormat::rgba8Unorm);
        const auto& session=manager.active();
        session.sceneUpload->executeUploadCommand([&](demo::rhi::CommandBuffer& cmd){
          // The upload packs tagged workflows into DrawUniforms and RTInstance.
          // The host material model stays ordinary metallic-roughness for edits.
          if(pages.residentPages)for(auto& mat:asset.materials)
            if(mat.baseColorTexture>=0 && pages.layouts.at(mat.baseColorTexture))
              mat.materialWorkflow=int(pages.layouts[mat.baseColorTexture]);
          binding = session.sceneUpload->commitSceneUploadPlan(asset, scene.plan, cmd);
          if(pages.residentPages)for(auto& mat:asset.materials)
            if(mat.materialWorkflow&0x400000)mat.materialWorkflow=0;
        });
        session.sceneUpload->waitForIdle();
        if(type!=RendererType::hmobile) session.giDebug->setDDGIEnabled(false);
        ++sceneUploads;
        // Keep the last pose actually consumed by this worker. Pending UI
        // revisions may be coalesced and must never become motion history.
        std::map<int,EvaluatedMesh> submittedMeshes;
        std::vector<int> settleMeshes;
        int warmup = 3;
        int activeMode = -1;
        Image back;
        do
        {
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
          if(!nodes.empty() || !materials.empty() || !deformations.empty()){
            if(deformations.empty()) session.sceneUpload->waitForRuntimeSceneReaders();
            if(auto reason = session.sceneUpload->updateRuntimeScene(asset,binding,{nodes,materials,{},deformations}))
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
              light.range=std::numeric_limits<float>::max();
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
          const int limit = settings.reference()?int(target):(settings.hybrid() && warmup>1 ? hybridFrames : warmup);
          uint32_t tvb2Triangles = 0;
          rhi::Extent2D renderSize{};
          const char* denoiser = "none";
          bool frontierVisibility = false, computeAtlas = false, asyncVisibility = false;
          bool reconstruction = false;
          int rasterHistoryFrames = 0;
          bool superseded=false;
          for(int i=0;i<limit;++i)
          {
            demo::RenderOutput output{};
            try { session.renderer->record({&params,&overrides},output); }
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
            nlohmann::json blocks=nlohmann::json::array();
            BenchmarkTimings timings;
            do {
              constexpr unsigned count=120;
              for(unsigned j=0;j<count;++j){
                demo::RenderOutput result{};
                session.renderer->record({&params,&overrides},result);
                if(!result.recorded || !result.contentValid || !result.submission.isValid()
                    || result.frontierVisibilityRecorded!=frontierVisibility
                    || result.asyncVisibility!=asyncVisibility || result.computeAtlas!=computeAtlas
                    || result.frontierReconstruction!=reconstruction)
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
              std::fprintf(stderr,"[FrontierBench] frames=%llu elapsed=%.3f fps=%.2f mean=%.2f min=%.2f\n",
                           static_cast<unsigned long long>(frames),seconds,fps,frames/seconds,slowest);
              std::fflush(stderr);
              std::lock_guard guard(mutex);
              if(stop) return;
            } while(seconds<request.benchmarkSeconds);
            benchmark={{"frames",frames},{"seconds",seconds},{"fps",frames/seconds},
                       {"min_block_fps",slowest},{"fps_per_120_frames",std::move(blocks)},
                       {"gpu_span_ms",timings.span.json()},{"gpu_pass_ms",nlohmann::json::object()}};
            for(const auto& [name,pass]:timings.passes)
              benchmark["gpu_pass_ms"][name]=pass.json();
          }
          if(!request.linearOutput.empty() &&
             !session.debugResources->exportResource(DebugResource::outputHdr,request.linearOutput.c_str()))
            throw std::runtime_error("Linear HDR export failed");
          warmup=1;
          back.rgba.resize(size_t(width)*height*4);
          if(!session.debugResources->readOutput(back.rgba)) throw std::runtime_error("Viewport readback failed");
          back.revision=request.revision;
          const auto elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started);
          const auto probeState = probes ? session.giDebug->getFlaxGIDebugSnapshot() : FlaxGIDebugSnapshot{};
          auto stats=nlohmann::json{
            {"benchmark",std::move(benchmark)},
            {"vg_lod_px",settings[Parameter::lodPixels]},{"vg_rt_px",settings[Parameter::proxyPixels]},
            {"vt_pages",bool(settings[Parameter::texturePages])},{"vt_resident",pages.residentPages},
            {"vt_virtual",pages.virtualPages},{"vt_mb",settings[Parameter::textureBudget]},{"lod_bytes",pages.derivedBytes},
            {"vg_clusters",pages.clusters},{"vg_shared_edges",pages.sharedEdges},
            {"proxy_meshes",pages.reducedMeshes},{"resident_base_triangles",pages.triangles},
            {"texture_bytes",asset.texturePayload.size()},{"reduced_textures",pages.reducedTextures},
            {"rt_frames",settings.hybrid()?limit:0},{"raster_frames",frontierRaster?limit:0},
            {"render_width",renderSize.width},{"render_height",renderSize.height},
            {"rt_upscale",bool(settings[Parameter::rayUpscale]) || settings[Parameter::resolutionBudget]>0 || settings[Parameter::frameBudget]>0},
            {"soft_sun",frontierRaster && bool(settings[Parameter::softSun])},
            {"rt_reconstruction_active",reconstruction},{"raster_history_frames",rasterHistoryFrames},
            {"rt_resolution_ms",settings[Parameter::resolutionBudget]},{"rt_frame_ms",settings[Parameter::frameBudget]},
            {"rt_guiding",bool(settings[Parameter::guiding])},{"rt_wavefront",bool(settings[Parameter::wavefront])},
            {"rt_light_tree",bool(settings[Parameter::lightTree])},{"rt_reuse",int(settings[Parameter::pathReuse])},
            {"vb_materials",frontierVisibility && bool(settings[Parameter::materialBins])},
            {"rt_motion",bool(settings[Parameter::objectMotion])},{"rt_cache",bool(settings[Parameter::worldCache])},
            {"rt_adaptive",bool(settings[Parameter::adaptiveRays]) || bool(settings[Parameter::wavefront])},{"rt_budget_ms",settings[Parameter::rayBudget]},
            {"cycles_lights",bool(settings[Parameter::cyclesLights])},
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
            {"deformed_nodes",request.deformations.size()},{"scene_uploads",sceneUploads},{"mode_switches",modeSwitches},
            {"revision",request.revision},{"frame_ms",elapsed.count()},
            {"nodes",asset.nodes.size()},{"primitives",asset.primitives.size()},
            {"materials",asset.materials.size()},{"textures",asset.textures.size()},
            {"width",width},{"height",height},{"ray_query",support.apiRayQuery},{"hybrid_compiled",support.frontierHybrid},
            {"rtgi",settings.hybrid() || support.rtgi},{"reflections",settings.hybrid() || support.reflections},
            {"rtao",support.rayTracedAO},{"direct",settings.hybrid() || support.directLighting}
          }.dump();
          {
            std::lock_guard lock(mutex);
            if(!pending.revision) {
              metrics=std::move(stats);
              std::swap(published,back);
            }
          }
          request = next();
        } while(request.revision && !request.scene && resident.samePipeline(request.settings));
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

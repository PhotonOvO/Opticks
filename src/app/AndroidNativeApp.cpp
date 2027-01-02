#include "../render/gpu_scene/SceneCandidate.h"
#include "../core/Common.h"
#ifdef MGIP_FIXED_WORLD_MDI
#include "../render/features/Geometry/FixedWorld.h"
#endif
#ifdef MGIP_FRAME_TRACE
#include "../core/FrameTrace.h"
#include "../core/IsaRun.h"
#endif
#include "../loader/GltfLoader.h"
#include "../render/gpu_scene/AsyncLoadingCoordinator.h"
#include "../render/view/Camera.h"
#ifdef MGIP_GPU_SKINNING
#include "../animation/AnimationPlayer.h"
#endif
#include "../render/view/SceneViewResolver.h"
#include "../render/renderer/RendererFactory.h"
#include "../render/renderer/MobileQuality.h"
#ifdef MGIP_TILE_DEFERRED
#include "BistroDusk.h"
#include "BistroGrass.h"
#endif
#if defined(MGIP_RASTER_LOD) && defined(MGIP_TILE_DEPTH)
#include "../scene/geometry/MobileMeshPartition.h"
#endif
#include <sys/system_properties.h>
#include <fstream>
#include "../render/features/Presentation/ImGuiRhiRenderer.h"

#include <android/asset_manager.h>
#include <android/log.h>
#include <android/window.h>
#if defined(MGIP_PLAYBACK_HEIGHT) && __ANDROID_API__ >= 30
#include <android/thermal.h>
#include "../render/renderer/MobileFrameBudget.h"
#include "../render/renderer/MobileTemporal.h"
#endif
#include <android_native_app_glue.h>
#include <imgui.h>
#include <backends/imgui_impl_android.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include "../scene/SceneAssetBuilder.h"
#include "../scene/RuntimeSceneUpdate.h"
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

bool extractAssetDir(AAssetManager* assetManager,
                     const std::string& assetDir,
                     const std::string& destDir)
{
  AAssetDir* dir = AAssetManager_openDir(assetManager, assetDir.c_str());
  if(dir == nullptr)
  {
    LOGE("Failed to open asset directory: %s", assetDir.c_str());
    return false;
  }

  std::string destPath = destDir + "/" + assetDir;
  std::filesystem::create_directories(destPath);

  const char* filename = nullptr;
  while((filename = AAssetDir_getNextFileName(dir)) != nullptr)
  {
    std::string assetPath = assetDir + "/" + filename;
    std::string outPath = destDir + "/" + assetPath;

    // Replacing the package must not reuse extracted assets from an older APK.
    AAsset* asset = AAssetManager_open(assetManager, assetPath.c_str(), AASSET_MODE_STREAMING);
    if(!asset) { AAssetDir_close(dir); return false; }
    FILE* outFile = fopen(outPath.c_str(), "wb");
    if(!outFile) { AAsset_close(asset); AAssetDir_close(dir); return false; }
    std::array<unsigned char, 32768> bytes;
    auto remaining = AAsset_getLength(asset);
    while(remaining > 0) {
      const auto n=AAsset_read(asset,bytes.data(),bytes.size());
      if(n<=0 || fwrite(bytes.data(),1,n,outFile)!=size_t(n)) break;
      remaining-=n;
    }
    AAsset_close(asset);
    if(fclose(outFile)!=0 || remaining!=0) {
      AAssetDir_close(dir);
      LOGE("Asset extraction failed: %s",assetPath.c_str());
      return false;
    }
  }

  AAssetDir_close(dir);
  return true;
}

class AndroidDemoApp
{
public:
  static demo::MobileQuality quality(android_app* app)
  {
    char name[PROP_VALUE_MAX]{};
    if (!__system_property_get("debug.mgip.quality", name)) {
      auto* file = AAssetManager_open(app->activity->assetManager, "Lighting/quality.txt", AASSET_MODE_BUFFER);
      if (!file) return demo::kDefaultMobileQuality;
      const auto length = AAsset_read(file, name, sizeof(name)-1);
      AAsset_close(file);
      if (length <= 0) throw std::runtime_error("Empty quality selection");
    }
    LOGI("Mobile quality: %s", name);
    return demo::parseMobileQuality(name);
  }

  explicit AndroidDemoApp(android_app* app)
      : m_app(app)
      , m_quality(quality(app))
      , m_rendering(demo::RendererFactory::create(demo::RendererType::mobile, demo::rhi::BackendType::vulkan,
                                                demo::mobileScreenFeatures(m_quality)))
  {
    demo::applyMobileQuality(m_quality, m_debugOptions);
#ifdef MGIP_TILE_DEFERRED
    char look[PROP_VALUE_MAX]{};
    __system_property_get("debug.mgip.look", look);
    if (auto* field = AAssetManager_open(app->activity->assetManager, "Lighting/bistro_dusk.ktx2", AASSET_MODE_STREAMING))
    {
      AAsset_close(field);
      m_debugOptions.bistroDusk = std::string_view(look) != "original";
      if (m_debugOptions.bistroDusk) demo::bistro::grade(m_debugOptions);
    }
    LOGI("[FrameTrace] look=%s", m_debugOptions.bistroDusk ? "dusk" : "original");
    char upscaler[PROP_VALUE_MAX]{}, velocity[PROP_VALUE_MAX]{};
    __system_property_get("debug.mgip.upscaler", upscaler);
    __system_property_get("debug.mgip.velocity", velocity);
    m_debugOptions.mobileSgsr2 = std::string_view(upscaler) != "taau";
#ifdef MGIP_FRAME_TRACE
    if(opticks_isa::enabled) m_debugOptions.mobileSgsr2 = !opticks_isa::taau;
#endif
    m_debugOptions.showVelocity = std::string_view(velocity) == "1";
    LOGI("[FrameTrace] resolve=%s vectors=rg16f visualize=%d",
         m_debugOptions.mobileSgsr2 ? "sgsr2" : "taau", m_debugOptions.showVelocity);
#endif
#if defined(MGIP_PLAYBACK_HEIGHT) && __ANDROID_API__ >= 30
    ceiling = m_debugOptions.renderScale;
    char pose[PROP_VALUE_MAX]{};
    if (__system_property_get("debug.mgip.pose", pose))
    {
      char* end = nullptr;
      const long second = std::strtol(pose, &end, 10);
      if (*end == 0 && second >= 0 && second < 120) fixedTime = float(second);
    }
    char hiz[PROP_VALUE_MAX]{};
    if (__system_property_get("debug.mgip.hiz", hiz) && std::string_view(hiz) == "0")
      m_debugOptions.enableGPUOcclusionCulling = false;
    LOGI("[FrameTrace] hiz=%d", m_debugOptions.enableGPUOcclusionCulling);
    char percent[PROP_VALUE_MAX]{};
    if (__system_property_get(fixedTime >= 0 ? "debug.mgip.pose_scale" : "debug.mgip.scale", percent))
    {
      char* end = nullptr;
      const long scale = std::strtol(percent, &end, 10);
      if (*end == 0 && scale >= 65 && scale <= 100)
        ceiling = m_debugOptions.renderScale = std::min(1.f, std::nextafter(float(scale) / 100.f, 1.f));
    }
    LOGI("[FrameTrace] fixed_time=%.1f", fixedTime);
#ifdef MGIP_FRAME_TRACE
    char route[PROP_VALUE_MAX]{};
    if (fixedTime < 0 && __system_property_get("debug.mgip.route_start", route))
    {
      char* end = nullptr;
      const long second = std::strtol(route, &end, 10);
      if (end != route && *end == 0 && second >= 0 && second < 120)
      {
        routeStart = float(second);
        LOGI("[FrameTrace] route_start=%ld", second);
      }
    }
#endif
#ifdef MGIP_GPU_SKINNING
    char animate[PROP_VALUE_MAX]{};
    animatePose = fixedTime >= 0 && __system_property_get("debug.mgip.animate", animate)
                  && std::string_view(animate) == "1";
#endif
    char jitter[PROP_VALUE_MAX]{};
    if (fixedTime >= 0 && __system_property_get("debug.mgip.jitter", jitter) &&
        std::string_view(jitter) == "0")
      m_debugOptions.taaJitterScale = 0.f;
#endif
  }

  ~AndroidDemoApp() { shutdown(); }

  void init(ANativeWindow* window)
  {
    if(window == nullptr || m_initialized)
    {
      return;
    }

    if(!m_rendering)
    {
      LOGE("%s", m_rendering.diagnostic.c_str());
      return;
    }
#ifdef MGIP_FRAME_TRACE
    char replay[PROP_VALUE_MAX]{};
    frame_trace::measureLightingReplay = __system_property_get("debug.mgip.lighting_replay", replay) &&
        std::string_view(replay) == "1";
    char bounds[PROP_VALUE_MAX]{};
    frame_trace::clockBounds = __system_property_get("debug.mgip.clock_bounds", bounds) == 1 &&
        bounds[0] == '1';
    char timeline[PROP_VALUE_MAX]{};
    frame_trace::measureCpuTimeline = __system_property_get("debug.mgip.cpu_wsi", timeline) == 1 &&
        timeline[0] == '1';
    char period[PROP_VALUE_MAX]{};
    __system_property_get("debug.mgip.stats", period);
    char* end = nullptr;
    const long stride = std::strtol(period, &end, 10);
    frame_trace::statisticsPeriod = *end == 0 && stride >= 1 && stride <= 600 ? unsigned(stride) : 0u;
    char phase[PROP_VALUE_MAX]{};
    __system_property_get("debug.mgip.submit_phase_us", phase);
    const long phaseUs = std::strtol(phase, &end, 10);
    frame_trace::submitPhaseUs = *end == 0 && phaseUs > 0 && phaseUs <= 16666 ? int(phaseUs) : 0;
#ifdef MGIP_OPAQUE_MATERIAL_ORDER
    char order[PROP_VALUE_MAX]{};
    if (__system_property_get("debug.mgip.material_order", order) == 1 && order[0] >= '0' && order[0] <= '2')
        frame_trace::materialOrder = unsigned(order[0] - '0');
#endif
    char spare[PROP_VALUE_MAX]{};
    frame_trace::sparePresentImage = frame_trace::submitPhaseUs != 0 &&
        __system_property_get("debug.mgip.spare_image", spare) == 1 && spare[0] == '1';
    if (!frame_trace::openTrace(m_app->activity->externalDataPath))
    {
      LOGE("Cannot open Android timing trace");
      return;
    }
#endif
#ifdef MGIP_PLAYBACK_HEIGHT
    ANativeActivity_setWindowFlags(m_app->activity, AWINDOW_FLAG_KEEP_SCREEN_ON, 0);
    // Keep the buffer at the panel aspect so PresentPass can letterbox the
    // fixed 16:9 scene before SurfaceFlinger scales it to the physical window.
    const int panelWidth = ANativeWindow_getWidth(window);
    const int panelHeight = ANativeWindow_getHeight(window);
    if (panelWidth <= 0 || panelHeight <= 0) throw std::runtime_error("Empty Android surface");
    constexpr int sceneWidth = MGIP_PLAYBACK_HEIGHT * 16 / 9;
    const double aspect = double(panelWidth) / panelHeight;
    const int bufferWidth = std::max(sceneWidth, int(std::lround(MGIP_PLAYBACK_HEIGHT * aspect)));
    const int bufferHeight = std::max(MGIP_PLAYBACK_HEIGHT, int(std::lround(sceneWidth / aspect)));
    LOGI("[FrameTrace] panel=%dx%d buffer=%dx%d", panelWidth, panelHeight, bufferWidth, bufferHeight);
    if (ANativeWindow_setBuffersGeometry(window, bufferWidth, bufferHeight, 0) != 0)
      throw std::runtime_error("Android window size rejected");
#if __ANDROID_API__ >= 30
    ANativeWindow_setFrameRate(window,60.0f,ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT);
#endif
#endif
    auto* bundled = AAssetManager_open(m_app->activity->assetManager, "Lighting/quality.txt", AASSET_MODE_BUFFER);
    if (bundled) {
    AAsset_close(bundled);
    const auto* root = m_app->activity->internalDataPath;
    if (!extractAssetDir(m_app->activity->assetManager, "Lighting", root))
      throw std::runtime_error("Cannot extract mobile lighting resources");
    const auto lighting = std::filesystem::path(root) / "Lighting";
    const auto environment = lighting / "environment.ktx2";
    if (!std::filesystem::is_regular_file(environment))
      throw std::runtime_error("Missing mobile HDR environment");
    setenv("MGIP_ENVIRONMENT_PATH", environment.c_str(), 1);
#ifdef MGIP_TILE_DEFERRED
    // An APK update can leave old assets in the app's extraction directory.
    if (m_debugOptions.bistroDusk) setenv("MGIP_BISTRO_DUSK", "1", 1);
    else unsetenv("MGIP_BISTRO_DUSK");
#endif
    std::ifstream probe(lighting / "probe.txt");
    auto& center = m_debugOptions.reflectionProbeCenter;
    auto& extent = m_debugOptions.reflectionProbeExtent;
    if (!(probe >> center.x >> center.y >> center.z >> extent.x >> extent.y >> extent.z))
      throw std::runtime_error("Invalid reflection probe bounds");
    }
    LOGI("Mobile render scale=%.2f AO=%d Bloom=%d TAA=%d IBL=%d", m_debugOptions.renderScale,
         m_debugOptions.enableAO, m_debugOptions.enableBloom, m_debugOptions.enableTAA, m_debugOptions.enableIBL);
    m_surface = m_rendering.surfaceFactory->createSurface();
    if(!m_surface || !m_rendering.renderer->initialize(window, *m_surface, true,
#ifdef MGIP_PLAYBACK_HEIGHT
        nullptr
#else
        std::make_unique<demo::ImGuiRhiRenderer>()
#endif
        ))
    {
      LOGE("Failed to initialize Android renderer");
      m_surface.reset();
      return;
    }

#ifdef MGIP_PLAYBACK_HEIGHT
    constexpr int32_t width = MGIP_PLAYBACK_HEIGHT * 16 / 9;
    constexpr int32_t height = MGIP_PLAYBACK_HEIGHT;
#else
    const int32_t width = std::max(1, ANativeWindow_getWidth(window));
    const int32_t height = std::max(1, ANativeWindow_getHeight(window));
#endif
    m_viewportSize = {static_cast<uint32_t>(width), static_cast<uint32_t>(height)};
    m_rendering.renderer->resize(m_viewportSize);

    m_camera.setPerspective(45.0f,
                            static_cast<float>(m_viewportSize.width) / static_cast<float>(m_viewportSize.height),
                            0.1f,
                            100.0f);
    m_camera.setPosition(glm::vec3(8.0f, 1.5f, 0.0f));
    m_camera.setYawPitch(180.0, 0.0);
    updateCamera();

    m_initialized = true;

    loadDefaultScene();
  }

  void shutdown()
  {
    if(!m_initialized)
    {
      return;
    }
    unloadModel();
    m_rendering.sceneUpload->waitForIdle();
    m_rendering.renderer->shutdown();
    m_surface.reset();
    m_initialized = false;
  }

  bool canRender() const
  {
    return m_initialized && m_app != nullptr && m_app->window != nullptr
           && m_app->activityState != APP_CMD_STOP;
  }

  void render()
  {
    if(!canRender())
    {
      return;
    }

    updateAsyncLoading();

#ifdef MGIP_PLAYBACK_HEIGHT
    constexpr int32_t width = MGIP_PLAYBACK_HEIGHT * 16 / 9;
    constexpr int32_t height = MGIP_PLAYBACK_HEIGHT;
#else
    const int32_t width = std::max(1, ANativeWindow_getWidth(m_app->window));
    const int32_t height = std::max(1, ANativeWindow_getHeight(m_app->window));
#endif
    demo::rhi::Extent2D requestedSize{static_cast<uint32_t>(width), static_cast<uint32_t>(height)};
    if(requestedSize.width != m_viewportSize.width || requestedSize.height != m_viewportSize.height)
    {
      m_viewportSize = requestedSize;
      m_rendering.renderer->resize(m_viewportSize);
      m_camera.setPerspective(45.0f,
                              static_cast<float>(m_viewportSize.width) / static_cast<float>(m_viewportSize.height),
                              0.1f,
                              100.0f);
      updateCamera();
    }

#ifdef MGIP_PLAYBACK_HEIGHT
    if(!m_modelLoaded) return;
    const auto now=Clock::now();
#ifdef MGIP_FRAME_TRACE
    if (frame_trace::measureCpuTimeline)
    {
      frame_trace::cpuTimeline = {};
      frame_trace::cpuTimeline.mark(frame_trace::CpuTimeline::Begin);
    }
#endif
    float elapsed=fixedTime >= 0 ? fixedTime : std::chrono::duration<float>(now-start).count();
#ifdef MGIP_FRAME_TRACE
    // Offset the whole animated scene. Leave frame pacing and the simulation delta untouched.
    if (routeStart >= 0) elapsed += routeStart;
#endif
    const float dt=std::chrono::duration<float>(now-previous).count();
    previous=now;
#if __ANDROID_API__ >= 30
    if (adaptiveScale && fixedTime < 0)
    {
      if (frames % 120 == 0 && thermal)
        hot = AThermal_getCurrentThermalStatus(thermal.get()) >= ATHERMAL_STATUS_MODERATE;
      double gpuMs = 0;
#ifdef MGIP_FRAME_TRACE
      gpuMs = frame_trace::lastGpuMs;
      frame_trace::lastGpuMs = 0;
#endif
      const float oldRange = budget.grassRange(softwareGrass);
      const float scale = budget.update(dt, gpuMs, hot, m_debugOptions.renderScale, ceiling,
                                        grassActive && !softwareGrass);
      if (oldRange != budget.grassRange(softwareGrass))
        LOGI("[FrameTrace] grass_range=%.1f elapsed=%.3f hot=%d", budget.grassRange(softwareGrass), elapsed, hot);
      if (scale != m_debugOptions.renderScale)
      {
        LOGI("[FrameTrace] scale=%.3f elapsed=%.3f hot=%d", scale, elapsed, hot);
        m_debugOptions.renderScale = scale;
      }
    }
#endif
    const float phase=std::fmod(elapsed,120.0f);
    if (m_bistro)
    {
      const float sample = phase * 60.0f;
      const auto index = static_cast<size_t>(sample);
      const auto& a = m_track[index % m_track.size()];
      const auto& b = m_track[(index + 1) % m_track.size()];
      const float u = sample - static_cast<float>(index);
      m_camera.setPosition(glm::mix(glm::vec3(a[0], a[1], a[2]), glm::vec3(b[0], b[1], b[2]), u));
      m_camera.setYawPitch(a[3] + u * std::remainder(b[3] - a[3], 360.f), glm::mix(a[4], b[4], u));
    }
    else
    {
      struct Pose {float t,x,y,z,yaw,pitch;};
      static constexpr Pose courtyard[]={
        {0,8,1.5f,0,180,0},{30,-8,1.6f,0,180,10},{35,-8,1.6f,3,0,0},
        {60,8,1.5f,3,0,0},{65,8,1.5f,0,-90,10},{90,-6,1.8f,0,-90,8},
        {93,-6,1.8f,0,90,0},{105,5,1.5f,0,90,0},{110,5,1.5f,0,180,0},{120,8,1.5f,0,180,0}};
      const Pose* path = courtyard;
      const size_t poseCount = std::size(courtyard);
      size_t i=1;
      while(i+1<poseCount && path[i].t<phase) ++i;
      const Pose a=path[i-1],b=path[i];
      const float u=(phase-a.t)/(b.t-a.t);
      m_camera.setPosition(glm::mix(glm::vec3(a.x,a.y,a.z),glm::vec3(b.x,b.y,b.z),u));
      m_camera.setYawPitch(glm::mix(a.yaw,b.yaw,u),glm::mix(a.pitch,b.pitch,u));
    }
    m_camera.update();
    demo::populateCameraUniforms(m_camera.getViewMatrix(),m_camera.getProjectionMatrix(),m_camera.getPosition(),m_cameraUniforms);
#if __ANDROID_API__ >= 30
    if (grassActive)
    {
      const float previousRange = grassRange;
      const float step = std::clamp(dt, 0.f, .05f) * 3.f;
      grassRange += std::clamp(budget.grassRange(softwareGrass)-grassRange, -step, step);
      const float windStep = fixedTime >= 0 || !frames ? 0.f : std::clamp(dt,0.f,.05f);
      m_cameraUniforms.shadowDirectionAndSlopeBias = glm::vec4(grassRange, previousRange, windStep, 0.f);
    }
#endif
    demo::RenderParams params{};
    params.viewportSize=m_viewportSize;
#ifdef MGIP_GPU_SKINNING
    params.skinning = &m_skinning;
    const float animationTime = animatePose ? std::chrono::duration<float>(now-start).count() : elapsed;
    params.dynamicCasterBounds = m_actor->sample(animationTime, m_actorWorld, m_skinning.skinPalette);
#ifdef MGIP_TILE_DEFERRED
    if (m_debugOptions.bistroDusk)
    {
      m_debugOptions.footCenters[0] = m_actor->footCenter(m_actorWorld, false);
      m_debugOptions.footCenters[1] = m_actor->footCenter(m_actorWorld, true);
    }
#endif
    demo::mobile::beginPose(m_skinning.skinPalette, m_skinning.previousPalette, m_poseValid && dt < .25f);
    if (frames % 120 == 0)
    {
      const auto b = params.dynamicCasterBounds;
      LOGI("[FrameTrace] pose=%u center=%.3f,%.3f,%.3f radius=%.3f", frames, b.x,b.y,b.z,b.w);
    }
#endif
    params.cameraUniforms=&m_cameraUniforms;
#if defined(MGIP_TILE_DEFERRED) && defined(MGIP_RASTER_LOD)
    params.grassPatches = m_grass;
#ifdef MGIP_FIXED_WORLD_MDI
    params.noCardTips = m_noCardTips;
#endif
#endif
    params.renderUi=false;
#ifdef MGIP_DIRECT_PRESENT
    params.presentOnly=true;
#endif
    params.timeSeconds=elapsed;
    params.deltaTime=dt;
    params.sceneLights=m_sceneModel->lights;
    params.sceneLightGltfNodes=m_sceneModel->nodes;
    params.lightSettings=m_lightSettings;
    params.lightSettings.shadowDistance=30;
#ifdef MGIP_TRACK_SHADOW_CACHE
    params.shadowCameraPath = m_shadowCameraPath;
#endif
    params.debugOptions=m_debugOptions;
#ifdef MGIP_NO_HIZ
    params.debugOptions.enableGPUOcclusionCulling=false;
#endif
#ifdef MGIP_DISABLE_FRUSTUM
    params.debugOptions.enableGPUFrustumCulling=false;
#endif
#else
    m_rendering.rendererUi->beginUiFrame();
    ImGui::Begin("VKDemo Android");
    ImGui::TextUnformatted("GPU Driven renderer");
    ImGui::Text("Viewport: %u x %u", m_viewportSize.width, m_viewportSize.height);
    ImGui::Text("FPS: %.1f", ImGui::GetIO().Framerate);
    if(m_modelLoaded && m_sceneModel.has_value())
    {
      ImGui::Separator();
      ImGui::Text("Scene: %s", m_sceneModel->name.c_str());
      ImGui::Text("Meshes: %zu  Materials: %zu  Textures: %zu",
                  m_sceneModel->meshes.size(),
                  m_sceneModel->materials.size(),
                  m_sceneModel->images.size());
    }
    else if(m_isLoading)
    {
      ImGui::Separator();
      ImGui::Text("Loading: %s", m_loadStatus.c_str());
    }
    ImGui::End();

    demo::RenderParams params{};
    params.viewportSize = m_viewportSize;
    params.deltaTime = ImGui::GetIO().DeltaTime;
    params.timeSeconds = static_cast<float>(ImGui::GetTime());
    params.cameraUniforms = &m_cameraUniforms;
    params.lightSettings = resolveLightSettings();
    params.debugOptions = m_debugOptions;
    params.gltfModel = m_uploadResult.has_value() ? &(*m_uploadResult) : nullptr;
    if(m_sceneModel.has_value())
    {
      params.sceneLights = m_sceneModel->lights;
      params.sceneLightGltfNodes = m_sceneModel->nodes;
    }
    params.renderUi = true;
    params.recordUi = []() {
      ImGui::Render();
    };

#endif
    demo::RenderOutput output{};
    m_rendering.renderer->record({&params}, output);
#ifdef MGIP_PLAYBACK_HEIGHT
    if(!output.recorded)throw std::runtime_error(output.diagnostic?output.diagnostic:"Android recording failed");
#ifdef MGIP_GPU_SKINNING
    // The frame slot has its own uploaded copy. Advance only after recording.
    demo::mobile::commitPose(m_skinning.skinPalette, m_skinning.previousPalette);
    m_poseValid = true;
#endif
#ifdef MGIP_FRAME_TRACE
    const double recordMs = std::chrono::duration<double, std::milli>(Clock::now() - now).count();
    if (frame_trace::measureCpuTimeline)
      frame_trace::cpuTimeline.write(static_cast<unsigned long long>(output.frameNumber));
    std::fprintf(frame_trace::trace, "[FrameTrace] serial=%u frame_id=%llu cpu_record_ms=%.4f\n",
                        frames + 1, static_cast<unsigned long long>(output.frameNumber), recordMs);
    if (routeStart >= 0)
      std::fprintf(frame_trace::trace, "route_clock %llu %.9g\n",
                   static_cast<unsigned long long>(output.frameNumber), elapsed);
    if (frames % 30 == 0) std::fflush(frame_trace::trace);
#endif
    if (frames++ % 300 == 0)
    {
      __android_log_print(ANDROID_LOG_INFO,"MGIP","[FrameTrace] frame=%u elapsed=%.3f render=%ux%u viewport=%ux%u",frames,elapsed,
       output.renderExtent.width,output.renderExtent.height,m_viewportSize.width,m_viewportSize.height);

    }
#endif
  }

  int32_t handleInput(AInputEvent* event)
  {
    if(event == nullptr)
    {
      return 0;
    }
#ifdef MGIP_PLAYBACK_HEIGHT
    return 0;
#else
    return ImGui_ImplAndroid_HandleInputEvent(event) ? 1 : 0;
#endif
  }

private:
  void updateCamera()
  {
    m_camera.update();
    const bool usingSceneCamera = m_sceneModel.has_value()
        && demo::populatePrimarySceneCameraUniforms(
            m_sceneModel->cameras,
            std::span<const demo::SceneNode>{},
            m_sceneModel->nodes,
            m_camera.getProjectionMatrix(),
            m_cameraUniforms);
    if(!usingSceneCamera)
    {
      demo::populateCameraUniforms(
          m_camera.getViewMatrix(), m_camera.getProjectionMatrix(), m_camera.getPosition(), m_cameraUniforms);
    }
  }

  [[nodiscard]] demo::DirectionalLightSettings resolveLightSettings() const
  {
    demo::DirectionalLightSettings settings = m_lightSettings;
    if(m_sceneModel.has_value())
    {
      (void)demo::applyPrimarySceneDirectionalLight(
          m_sceneModel->lights,
          std::span<const demo::SceneNode>{},
          m_sceneModel->nodes,
          settings);
    }
    return settings;
  }

  void loadDefaultScene()
  {
    if(m_app == nullptr || m_app->activity == nullptr)
    {
      return;
    }

    AAssetManager* assetManager = m_app->activity->assetManager;
    const char* internalPath = m_app->activity->internalDataPath;
    if(assetManager == nullptr || internalPath == nullptr)
    {
      LOGE("Missing asset manager or internal data path");
      return;
    }

    m_isLoading = true;
    m_loadStatus = "Extracting assets...";

    AAsset* bistro = AAssetManager_open(assetManager, "Bistro/bistro.gltf", AASSET_MODE_STREAMING);
    m_bistro = bistro != nullptr;
#ifdef MGIP_TRACK_SHADOW_CACHE
    m_shadowCameraPath.clear();
#endif
    if (bistro) AAsset_close(bistro);
#ifdef MGIP_PLAYBACK_HEIGHT
    if (m_bistro)
    {
      m_track.resize(120 * 60);
      const size_t bytes = m_track.size() * sizeof(m_track.front());
      std::unique_ptr<AAsset, decltype(&AAsset_close)> track(
          AAssetManager_open(assetManager, "Bistro/camera.bin", AASSET_MODE_BUFFER), AAsset_close);
      if (!track || AAsset_getLength(track.get()) != static_cast<off_t>(bytes)
          || AAsset_read(track.get(), m_track.data(), bytes) != static_cast<int>(bytes))
        throw std::runtime_error("Invalid Bistro camera track");
#ifdef MGIP_TRACK_SHADOW_CACHE
      // Reuse playback's yaw/pitch convention. Only the poses are immutable,
      // the renderer fits its actual projection, split and light direction.
      m_shadowCameraPath.reserve(m_track.size());
      auto camera = m_camera;
      for (const auto& pose : m_track)
      {
        camera.setPosition(glm::vec3(pose[0], pose[1], pose[2]));
        camera.setYawPitch(pose[3], pose[4]);
        m_shadowCameraPath.push_back(glm::inverse(camera.getViewMatrix()));
      }
#endif
      LOGI("[FrameTrace] Bistro camera samples=%zu", m_track.size());
    }
#endif
    const std::string assetDir = m_bistro ? "Bistro" : "Sponza";
    if(!extractAssetDir(assetManager, assetDir, internalPath))
    {
      m_isLoading = false;
      m_loadStatus = "Asset extraction failed";
      LOGE("Failed to extract asset directory: %s", assetDir.c_str());
      return;
    }

    std::string gltfPath = std::string(internalPath) + "/" + assetDir + (m_bistro ? "/bistro.gltf" : "/Sponza.gltf");
    LOGI("Loading glTF from: %s", gltfPath.c_str());

    m_loadStatus = "Parsing glTF...";
#ifdef MGIP_FRAME_TRACE
    setenv("MGIP_TRACE_TEXTURES", "1", 1);
#endif
    demo::GltfLoader loader;
    demo::GltfModel model;
    if(!loader.load(gltfPath, model))
    {
      m_isLoading = false;
      m_loadStatus = "glTF parse failed";
      LOGE("Failed to load glTF: %s", loader.getLastError().c_str());
      return;
    }

    LOGI("Parsed glTF: %s (%zu meshes, %zu materials, %zu textures)",
         model.name.c_str(), model.meshes.size(), model.materials.size(), model.images.size());

    m_loadStatus = "Preparing GPU upload...";
#ifdef MGIP_PLAYBACK_HEIGHT
    demo::SceneAssetBuilder::BuildOptions build{};
#ifdef MGIP_TILE_DEFERRED
    if (m_debugOptions.bistroDusk) demo::bistro::relight(model);
#if defined(MGIP_RASTER_LOD) && __ANDROID_API__ >= 30
    char grass[PROP_VALUE_MAX]{};
    __system_property_get("debug.mgip.grass", grass);
    size_t grassTufts = 0;
    m_grass.clear();
    if (m_bistro && std::string_view(grass) != "0")
    {
      // An older APK may have left unrelated files in the extraction directory.
      if (auto* patches = AAssetManager_open(assetManager, "Bistro/grass-patches.bin", AASSET_MODE_STREAMING))
      {
        AAsset_close(patches);
        grassTufts = demo::grass::plant(model, std::filesystem::path(gltfPath).parent_path(),
                                      std::string_view(grass) == "cards" ? nullptr : &m_grass);
      }
    }
    grassActive = grassTufts > 0;
    softwareGrass = !m_grass.empty();
    grassRange = budget.grassRange(softwareGrass);
    LOGI("[FrameTrace] grassTufts=%zu raster=%s grass_range=%.1f", grassTufts,
         !grassActive ? "off" : m_grass.empty() ? "cards" : "software", grassActive ? grassRange : 0.f);
#endif
#endif
#if __ANDROID_API__ >= 30
    char adaptive[PROP_VALUE_MAX]{};
    __system_property_get("debug.mgip.adaptive", adaptive);
    adaptiveScale = std::string_view(adaptive) == "1";
#if defined(MGIP_RASTER_LOD) && defined(MGIP_TILE_DEPTH)
    // The native 720p grass preset keeps its actual render extent on a
    // normal launch as well as in a fixed-budget benchmark.
    if (!adaptive[0])
      adaptiveScale = !(softwareGrass && MGIP_PLAYBACK_HEIGHT == 720 && m_quality == demo::MobileQuality::quality);
#endif
    LOGI("[FrameTrace] adaptive=%d", adaptiveScale);
#endif
#ifdef MGIP_RASTER_LOD
    build.buildMeshLod = true;
#endif
#ifdef MGIP_GPU_SKINNING
    const auto base = std::filesystem::path(gltfPath).parent_path();
    m_actor = std::make_unique<demo::animation::AnimationPlayer>(
        base / "skeleton.ozz", base / "dance.ozz", base / "actor.skin");
#endif
#if defined(MGIP_RASTER_LOD) && defined(MGIP_TILE_DEPTH)
#ifdef MGIP_GPU_SKINNING
    const int actorMesh = int(m_actor->meshIndex());
#else
    const int actorMesh = -1;
#endif
    demo::partitionMobileMeshes(model, actorMesh);
    LOGI("[FrameTrace] spatial partitions=%zu", model.meshes.size());
#endif
#ifdef MGIP_GPU_SKINNING
    const auto actor = std::find_if(model.meshes.begin(), model.meshes.end(), [&](const auto& mesh) {
      return mesh.documentMeshIndex == int(m_actor->meshIndex());
    });
    if (actor == model.meshes.end() || actor->positions.size() / 3 * 4 != m_actor->influences().size())
      throw std::runtime_error("Dance mesh does not match SKN1");
    const auto node = std::find_if(model.nodes.begin(), model.nodes.end(), [&](const auto& n) {
      return n.documentNodeIndex == actor->documentNodeIndex;
    });
    if (node == model.nodes.end()) throw std::runtime_error("Dance node missing");
    m_actorWorld = node->worldTransform;
    actor->tangents.assign(m_actor->influences().begin(), m_actor->influences().end());
    LOGI("[FrameTrace] Ozz dance mesh=%d duration=%.4f", actor->documentMeshIndex, m_actor->duration());
#endif
#ifdef MGIP_FIXED_WORLD_MDI
    m_noCardTips = !m_grass.empty() && std::all_of(model.meshes.begin(), model.meshes.end(),
        [](const auto& mesh) { return demo::fixed_world::noCardTips(mesh.tangents); });
#ifdef MGIP_FRAME_TRACE
    char fixed[PROP_VALUE_MAX]{};
    if (__system_property_get("debug.mgip.fixed_world", fixed) == 1 && fixed[0] == '0')
        m_noCardTips = false;
#endif
#endif
    auto asset = demo::SceneAssetBuilder::build(model,build);
#ifdef MGIP_GPU_SKINNING
    asset.meshes.at(size_t(actor - model.meshes.begin())).skinned = true;
#endif
    auto scene=demo::prepareRuntimeScene(std::move(asset));
    m_rendering.sceneUpload->executeUploadCommand([&](demo::rhi::CommandBuffer& cmd){
        binding=m_rendering.sceneUpload->commitSceneUploadPlan(scene.asset,scene.plan,cmd);
    });
    m_rendering.sceneUpload->waitForIdle();
    resident.emplace(std::move(scene.asset));
    // Retain only the light inputs after upload. Do not duplicate mesh or texture payloads.
    m_sceneModel.emplace();
    m_sceneModel->lights = std::move(model.lights);
    m_sceneModel->nodes = std::move(model.nodes);
    m_lightSettings = resolveLightSettings();
#ifdef MGIP_TILE_DEFERRED
    if (m_debugOptions.bistroDusk) demo::bistro::sun(m_lightSettings);
#endif
    for(const auto& light : m_sceneModel->lights) {
      if(light.type == demo::SceneLightType::point) {
        LOGI("[FrameTrace] first point intensity=%.4f", light.intensity);
        break;
      }
    }
    LOGI("[FrameTrace] glTF lights=%zu nodes=%zu", m_sceneModel->lights.size(), m_sceneModel->nodes.size());
    m_modelLoaded=true;
    m_isLoading=false;
    start=previous=Clock::now();
#ifdef MGIP_GPU_SKINNING
    m_poseValid = false;
#endif
    frames=0;
    __android_log_print(ANDROID_LOG_INFO,"MGIP","[FrameTrace] %s ready", assetDir.c_str());
#else
    m_sceneModel = std::move(model);
    updateCamera();
    m_uploadResult.emplace();
    m_rendering.sceneUpload->initializeGltfUploadResult(*m_sceneModel, *m_uploadResult);

    m_asyncCoordinator.emplace();
    m_asyncCoordinator->beginOneShot(*m_sceneModel);
    m_rendering.sceneUpload->setSceneRenderingSuspended(true);
#endif
  }

  void updateAsyncLoading()
  {
    if(!m_asyncCoordinator.has_value() || !m_sceneModel.has_value() || !m_uploadResult.has_value())
    {
      return;
    }

    if(m_asyncCoordinator->hasPendingBatches())
    {
      demo::AsyncLoadingCoordinator::UploadBatch batch = m_asyncCoordinator->takeNextBatch();
      if(!batch.meshIndices.empty() || !batch.materialIndices.empty() || !batch.textureIndices.empty())
      {
        m_loadStatus = "Uploading scene assets...";
        m_rendering.sceneUpload->executeUploadCommand([this, &batch](demo::rhi::CommandBuffer& cmd) {
          m_rendering.sceneUpload->uploadGltfModelBatch(*m_sceneModel,
                                          batch.textureIndices,
                                          batch.materialIndices,
                                          batch.meshIndices,
                                          *m_uploadResult,
                                          cmd);
        });
        m_asyncCoordinator->markBatchUploaded(batch);
      }
    }

    const demo::AsyncLoadingCoordinator::LoadProgress& progress = m_asyncCoordinator->getProgress();
    if(progress.isComplete)
    {
      m_rendering.sceneUpload->waitForIdle();
      m_rendering.sceneUpload->setSceneRenderingSuspended(false);
      m_modelLoaded = true;
      m_isLoading = false;
      m_loadStatus = "Done";
      m_asyncCoordinator.reset();
      LOGI("Scene upload complete");
    }
  }

  void unloadModel()
  {
    m_asyncCoordinator.reset();
    m_rendering.sceneUpload->setSceneRenderingSuspended(false);
    if(m_uploadResult.has_value())
    {
      m_rendering.sceneUpload->waitForIdle();
      m_rendering.sceneUpload->destroyGltfResources(*m_uploadResult);
      m_uploadResult.reset();
    }
    m_sceneModel.reset();
    m_modelLoaded = false;
    m_isLoading = false;
  }

#ifdef MGIP_PLAYBACK_HEIGHT
  using Clock=std::chrono::steady_clock;
  Clock::time_point start{},previous{};
  unsigned frames{};
  float fixedTime = -1;
#ifdef MGIP_FRAME_TRACE
  float routeStart = -1;
#endif
#if __ANDROID_API__ >= 30
  demo::MobileFrameBudget budget;
  bool grassActive{}, softwareGrass{};
  float grassRange{};
  bool adaptiveScale{}, hot{};
  float ceiling{};
  std::unique_ptr<AThermalManager, decltype(&AThermal_releaseManager)> thermal{
      AThermal_acquireManager(), AThermal_releaseManager};
#endif
  std::optional<demo::SceneAsset> resident;
  demo::SceneUploadResult binding;
#endif
  android_app* m_app{nullptr};
  bool m_initialized{false};
  std::unique_ptr<demo::rhi::Surface> m_surface;
  demo::MobileQuality m_quality;
  demo::RendererCreateResult m_rendering;
#ifdef MGIP_PLAYBACK_HEIGHT
  // Baked little-endian XYZ, yaw, pitch at 60 Hz. Indexed by time, never by frame count.
  std::vector<std::array<float, 5>> m_track;
#ifdef MGIP_TRACK_SHADOW_CACHE
  std::vector<glm::mat4> m_shadowCameraPath;
#endif
#endif
#ifdef MGIP_GPU_SKINNING
  std::unique_ptr<demo::animation::AnimationPlayer> m_actor;
  glm::mat4 m_actorWorld{1.0f};
#endif
  bool m_bistro = false;
#if defined(MGIP_TILE_DEFERRED) && defined(MGIP_RASTER_LOD)
  demo::grass::Field m_grass;
#ifdef MGIP_FIXED_WORLD_MDI
  bool m_noCardTips{};
#endif
#endif
  demo::Camera m_camera;
  demo::rhi::Extent2D m_viewportSize{1, 1};
  shaderio::CameraUniforms m_cameraUniforms{};
#ifdef MGIP_GPU_SKINNING
  shaderio::SkinningUniforms m_skinning{};
  bool m_poseValid = false;
  bool animatePose = false;
#endif
  demo::DirectionalLightSettings m_lightSettings{};
  demo::DebugPassOptions m_debugOptions{};

  std::optional<demo::GltfModel> m_sceneModel;
  std::optional<demo::GltfUploadResult> m_uploadResult;
  std::optional<demo::AsyncLoadingCoordinator> m_asyncCoordinator;
  bool m_modelLoaded{false};
  bool m_isLoading{false};
  std::string m_loadStatus;
};

void handleCommand(android_app* app, int32_t command)
{
  auto* demoApp = static_cast<AndroidDemoApp*>(app->userData);
  if(demoApp == nullptr)
  {
    return;
  }

  switch(command)
  {
    case APP_CMD_INIT_WINDOW:
      demoApp->init(app->window);
      break;
    case APP_CMD_TERM_WINDOW:
      demoApp->shutdown();
      break;
    default:
      break;
  }
}

int32_t handleInput(android_app* app, AInputEvent* event)
{
  auto* demoApp = static_cast<AndroidDemoApp*>(app->userData);
  return demoApp != nullptr ? demoApp->handleInput(event) : 0;
}

}  // namespace

void android_main(android_app* app)
{
  utils::Logger& logger = utils::Logger::getInstance();
  logger.enableFileOutput(false);
  logger.setLogCallback([](utils::Logger::LogLevel, const std::string& line) {
    __android_log_write(ANDROID_LOG_INFO, "MGIP", line.c_str());
  });
  logger.setShowFlags(utils::Logger::eSHOW_TIME);
  logger.setLogLevel(utils::Logger::LogLevel::eINFO);

  try {
#ifdef MGIP_FRAME_TRACE
  opticks_isa::init(app->activity->internalDataPath);
#endif
  AndroidDemoApp demoApp(app);
  app->userData = &demoApp;
  app->onAppCmd = handleCommand;
  app->onInputEvent = handleInput;

  while(true)
  {
    int events = 0;
    android_poll_source* source = nullptr;
    // Without a drawable window, wait for the next lifecycle/input event.
    // Recheck after each command so INIT_WINDOW can start drawing immediately.
    while(ALooper_pollOnce(demoApp.canRender() ? 0 : -1, nullptr, &events,
                           reinterpret_cast<void**>(&source)) >= 0)
    {
      if(source != nullptr)
      {
        source->process(app, source);
      }
      if(app->destroyRequested != 0)
      {
        demoApp.shutdown();
        return;
      }
    }

    demoApp.render();
  }
  } catch(const std::exception& error) {
    __android_log_print(ANDROID_LOG_ERROR,"MGIP","Android rendering failed: %s",error.what());
    app->userData = nullptr;
    app->onAppCmd = nullptr;
    app->onInputEvent = nullptr;
    ANativeActivity_finish(app->activity);
    // Allow native_app_glue to acknowledge TERM_WINDOW and DESTROY after a failure.
    while (!app->destroyRequested) {
      android_poll_source* source = nullptr;
      int events = 0;
      if (ALooper_pollOnce(-1, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0 && source)
        source->process(app, source);
    }
  }
}

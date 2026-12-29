#include "FeatureCatalog.h"
#include "../render/renderer/MobileQuality.h"
#include "../rhi/RHIFactory.h"
#include <json.hpp>
#include <algorithm>
#include <stdexcept>
#include <charconv>

namespace demo::host {
namespace {
using P = Parameter;
using K = Kind;
constexpr const char* pipelines[]{"Mobile","Frontier","HMobile"};
constexpr RendererType types[]{RendererType::mobile,RendererType::frontier,RendererType::hmobile};
constexpr const char* frontierModes[]{"DiagnosticRaster","PathTracing","HybridRT"};
constexpr const char* vtModes[]{"Auto","Atlas","Sparse"};
constexpr const char* shiftModes[]{"Replay","Reconnect","Hybrid"};
constexpr const char* reuseModes[]{"Off","GI","PT"};
constexpr const char* rayViews[]{"Beauty","DirectDiffuse","DirectSpecular","IndirectDiffuse","IndirectSpecular","Visibility","SelectedLight","Reservoir","DiffuseHit","SpecularHit","Roughness","Motion","FilteredDiffuse","FilteredSpecular","Noisy","Normal","ReflectionMotion","Depth","Albedo","Metallic","Emission","Transmission","F0","Layers","Interface","CacheMean","CacheStats","CacheKey","CacheGrid","CacheDirections","ReservoirTest","GuideStats","GuideGrid","GuideDirection","GuideTest","TransmittedDirect","OpaqueDirect","RawMean"};
constexpr const char* outputs[]{"Beauty","Albedo","Normal","Depth","Roughness","Metallic","Emission","Transmission","F0","TransportTest","Layers","Interface","Boundary","Refracted","Transmittance","ExitRay"};
// Identical public channels for raster + HybridRT, independent of visibility backend.
constexpr const char* frontierOutputs[]{"Beauty","Direct","IndirectDiffuse","IndirectSpecular","Emission",
                                        "Albedo","Normal","Roughness","Metallic","ViewDepth","Raw","Sun","Local","Motion","Transmission","F0"};
constexpr const char* views[]{"Shaded","Albedo","Normal","View depth","Roughness","Metallic","Occlusion","Cluster heatmap","Velocity","Probes","DDGI Irradiance","DDGI Visibility","DDGI Cascades"};
constexpr const char* probeCascades[]{"Near","Far","Both","Outer","All"};
constexpr const char* tonemappers[]{"ACES","AgX","HdrLut"};
constexpr FeatureParameter entries[]{
  {P::pipeline,"pipeline","Pipeline","Renderer",K::choice,0,0,2,"","",pipelines},
  {P::scale,"scale","Render scale","Renderer",K::scalar,1,0.25f,1},
  {P::frustum,"frustum","Frustum culling","Visibility",K::toggle,0,0,1},
  {P::occlusion,"occlusion","Occlusion culling","Visibility",K::toggle,0,0,1},
  {P::clustered,"clustered","Clustered lighting","Lighting",K::toggle,1,0,1,"Frontier"},
  {P::atlas,"atlas","Shadow atlas","Lighting",K::toggle,0,0,1,"Frontier"},
  {P::shadow,"shadow","Shadow strength","Lighting",K::scalar,1,0,1},
  {P::pointLights,"point_lights","Point lights","Lighting",K::toggle,1,0,1},
  {P::power,"point_power","Intensity scale","Lighting",K::scalar,4,0,20,"","point_lights"},
  {P::gtao,"gtao","GTAO","Screen Space",K::toggle,0,0,1},
  {P::radius,"ao_radius","Radius","Screen Space",K::scalar,12,0.1f,50,"","gtao"},
  {P::intensity,"ao_intensity","Intensity","Screen Space",K::scalar,1,0,4,"","gtao"},
  {P::ssr,"ssr","SSR","Screen Space",K::toggle,0,0,1},
  {P::thickness,"ssr_thickness","Thickness","Screen Space",K::scalar,0.3f,0.01f,2,"","ssr"},
  {P::taa,"taa","TAA","Post Process",K::toggle,0,0,1},
  {P::bloom,"bloom","Bloom","Post Process",K::toggle,0,0,1},
  {P::bloomPower,"bloom_power","Bloom intensity","Post Process",K::scalar,0.1f,0,2,"","bloom"},
  {P::exposure,"exposure","Exposure","Post Process",K::scalar,1,0.01f,12},
  {P::saturation,"saturation","Saturation","Post Process",K::scalar,1,0,2},
  {P::contrast,"contrast","Contrast","Post Process",K::scalar,1,0.25f,2},
  {P::tonemap,"tonemap","Tone mapping","Post Process",K::choice,0,0,2,"","",tonemappers},
  {P::rtgi,"rtgi","RTGI","Ray Tracing",K::toggle,0,0,1,"HMobile"},
  {P::reflections,"reflections","Reflections","Ray Tracing",K::toggle,0,0,1,"HMobile","rtgi"},
  {P::rtao,"rtao","RTAO","Ray Tracing",K::toggle,0,0,1,"HMobile"},
  {P::direct,"direct","Direct lighting","Ray Tracing",K::toggle,0,0,1,"HMobile"},
  {P::debugView,"debug_view","View","Debug",K::choice,0,0,12,"","",views},
  {P::stats,"stats","Show statistics","Debug",K::toggle,1,0,1},
  {P::frontierMode,"frontier_mode","Frontier mode","Renderer",K::choice,0,0,2,"Frontier","",frontierModes},
  {P::samples,"pt_samples","Target SPP","Renderer",K::scalar,4,1,4096,"Frontier"},
  {P::bounces,"pt_bounces","Bounces","Renderer",K::scalar,4,1,12,"Frontier"},
  {P::seed,"pt_seed","Seed","Renderer",K::scalar,0,0,16777215,"Frontier"},
  {P::block,"pt_block","Samples per dispatch","Renderer",K::scalar,4,1,32,"Frontier"},
  {P::aov,"pt_aov","Reference output","Renderer",K::choice,0,0,15,"Frontier","",outputs},
  {P::sky,"pt_sky","HDR environment intensity","Lighting",K::scalar,0,0,100},
  {P::skyYaw,"pt_sky_yaw","Environment yaw (degrees)","Lighting",K::scalar,0,-180,180,"Frontier"},
  {P::restir,"rt_restir","ReSTIR DI","Lighting",K::toggle,1,0,1,"Frontier"},
  {P::compact,"rt_compact","Compact reflection tiles","Lighting",K::toggle,1,0,1,"Frontier"},
  {P::raySamples,"rt_samples","Rays per lobe","Lighting",K::scalar,1,1,8,"Frontier"},
  {P::rayBounces,"rt_bounces","Secondary bounces","Lighting",K::scalar,1,1,4,"Frontier"},
  {P::rayDistance,"rt_distance","Ray distance","Lighting",K::scalar,1000,0.1f,100000,"Frontier"},
  {P::rayBias,"rt_bias","Ray offset","Lighting",K::scalar,0.001f,0.00001f,0.1f,"Frontier"},
  {P::rayView,"rt_view","Hybrid output","Renderer",K::choice,0,0,37,"Frontier","",rayViews},
  {P::previewSun,"preview_sun","Sun when scene has no lights","Lighting",K::toggle,0,0,1,"HMobile"},
  {P::probeGI,"probe_gi","DDGI (RT probes)","Ray Tracing",K::toggle,1,0,1,"HMobile"},
  {P::probeCascade,"probe_cascade","Probe cascade","Debug",K::choice,0,0,4,"HMobile","probe_gi",probeCascades},
  {P::probeBrightness,"probe_brightness","Probe brightness","Debug",K::scalar,2,0.05f,32,"HMobile","probe_gi"},
  {P::probeMultiBounce,"probe_multi_bounce","DDGI multi-bounce","Ray Tracing",K::toggle,1,0,1,"HMobile","probe_gi"},
  {P::tvb2,"tvb2","Compute visibility (Frontier / HMobile)","Renderer",K::toggle,0,0,1},
  {P::cyclesLights,"cycles_lights","Cycles inverse-square lights","Lighting",K::toggle,0,0,1,"Frontier"},
  {P::rayFrames,"rt_frames","Hybrid still frames","Renderer",K::scalar,8,1,4096,"Frontier"},
  {P::objectMotion,"rt_motion","Object and deformation motion","Lighting",K::toggle,0,0,1,"Frontier"},
  {P::worldCache,"rt_cache","World radiance cache","Lighting",K::toggle,0,0,1,"Frontier"},
  {P::adaptiveRays,"rt_adaptive","Adaptive rays","Lighting",K::toggle,0,0,1,"Frontier"},
  {P::rayBudget,"rt_budget_ms","Hybrid lighting budget (ms)","Lighting",K::scalar,0,0,100,"Frontier"},
  {P::rayUpscale,"rt_upscale","Temporal reconstruction","Renderer",K::toggle,0,0,1,"Frontier"},
  {P::resolutionBudget,"rt_resolution_ms","Hybrid resolution budget (ms)","Renderer",K::scalar,0,0,200,"Frontier"},
  {P::lightTree,"rt_light_tree","Light tree","Lighting",K::toggle,0,0,1,"Frontier"},
  {P::pathReuse,"rt_reuse","Path reuse (experimental)","Lighting",K::choice,0,0,2,"Frontier","",reuseModes},
  {P::guiding,"rt_guiding","Diffuse path guiding","Lighting",K::toggle,0,0,1,"Frontier"},
  {P::wavefront,"rt_wavefront","Wavefront path tracing","Lighting",K::toggle,0,0,1,"Frontier"},
  {P::materialBins,"vb_materials","VB2 compute materials","Renderer",K::toggle,0,0,1,"Frontier"},
  {P::lodPixels,"vg_lod_px","GPU LOD error (px)","Renderer",K::scalar,0,0,32,"Frontier"},
  {P::proxyPixels,"vg_rt_px","Shared scene LOD error (px)","Renderer",K::scalar,0,0,32,"Frontier"},
  {P::textureBudget,"vt_mb","Texture payload budget (MiB)","Renderer",K::scalar,0,0,16384,"Frontier"},
  {P::frameBudget,"rt_frame_ms","GPU graph budget (ms)","Renderer",K::scalar,0,0,200,"Frontier"},
  {P::texturePages,"vt_pages","Paged base color","Renderer",K::toggle,0,0,1,"Frontier"},
  {P::raySeed,"rt_seed","Hybrid seed","Lighting",K::scalar,0,0,16777215,"Frontier"},
  {P::queueCapacity,"rt_queue_capacity","Wavefront batch slots","Lighting",K::scalar,262144,64,262144,"Frontier","rt_wavefront"},
  {P::rayDenoise,"rt_denoise","Denoise indirect lighting","Lighting",K::toggle,1,0,1,"Frontier"},
  {P::cacheSlots,"rt_cache_slots","Radiance cache slots (power of two)","Lighting",K::scalar,131072,64,262144,"Frontier","rt_cache"},
  {P::reuseTime,"rt_reuse_temporal","Temporal path reuse","Lighting",K::toggle,1,0,1,"Frontier","rt_reuse"},
  {P::reuseSpace,"rt_reuse_spatial","Spatial path reuse","Lighting",K::toggle,1,0,1,"Frontier","rt_reuse"},
  {P::reuseValidate,"rt_reuse_validate","Revalidate selected path","Lighting",K::toggle,1,0,1,"Frontier","rt_reuse"},
  {P::shiftMapping,"rt_shift","Spatial path mapping","Lighting",K::choice,2,0,2,"Frontier","rt_reuse",shiftModes},
  {P::lodTransition,"vg_transition","Stable cluster transitions","Renderer",K::toggle,1,0,1,"Frontier"},
  {P::vtStream,"vt_stream","Virtual material textures","Renderer",K::toggle,0,0,1,"Frontier"},
  {P::vtStorage,"vt_storage","Virtual texture storage","Renderer",K::choice,0,0,2,"Frontier","vt_stream",vtModes},
  {P::blasBudget,"vg_blas_mb","Resident BLAS budget (MiB)","Renderer",K::scalar,0,0,65536,"Frontier"},
  {P::geometryBudget,"vg_geometry_mb","Geometry arena (MiB)","Renderer",K::scalar,0,0,4095,"Frontier"},
  {P::residentBudget,"vg_resident_mb","Shared residency budget (MiB)","Renderer",K::scalar,0,0,65536,"Frontier"},
  {P::frontierAov,"frontier_aov","Frontier linear output","Debug",K::choice,0,0,
      float(std::size(frontierOutputs)-1),"Frontier","",frontierOutputs},
  {P::rasterFrames,"raster_frames","Raster still frames","Renderer",K::scalar,3,1,128,"Frontier"},
  {P::softSun,"soft_sun","Contact-hardening sun shadows","Lighting",K::toggle,0,0,1,"Frontier"},
};
static_assert(std::size(entries)==size_t(P::count));
static_assert([]{for(size_t i=0;i<std::size(entries);++i) if(size_t(entries[i].id)!=i)return false; return true;}());
}
std::span<const FeatureParameter> catalog() { return entries; }

const std::string& schema()
{
  static const auto metadata=[]{
    nlohmann::json list = nlohmann::json::array();
    for(const auto& p : entries)
    {
      nlohmann::json row{{"key",p.key},{"label",p.label},{"group",p.group},
        {"kind",p.kind==K::toggle?"bool":p.kind==K::choice?"enum":"float"},
        {"default",p.initial},{"min",p.low},{"max",p.high},{"pipeline",p.pipeline},{"parent",p.parent}};
      for(size_t i=0;i<p.choices.size();++i)
      {
        nlohmann::json option{{"name",p.choices[i]},{"value",i},{"available",true}};
        if(p.id==P::pipeline)
        {
          auto backend=backendFor(types[i],rhi::defaultBackend());
          option["backend"]=rhi::toString(backend);
          option["available"]=rhi::isBackendAvailable(backend);
        }
        row["options"].push_back(option);
      }
      list.push_back(std::move(row));
    }
    return list.dump();
  }();
  return metadata;
}

RenderSettings::RenderSettings()
{
  for(auto& p:entries) values[size_t(p.id)]=p.initial;
}
void RenderSettings::applyBistroQuality()
{
  set("pipeline","Frontier");
  set("frustum","1");
  set("pt_sky","0.3");
  set("point_power","1");
  set("tonemap","AgX");
  set("gtao","1");
  set("ssr","1");
  set("taa","1");
  set("bloom","1");
  set("raster_frames","32");
  set("soft_sun","1");
  set("rt_samples","2");
  set("rt_bounces","3");
  set("rt_frames","32");
  set("rt_motion","1");
  set("rt_upscale","1");
}
void RenderSettings::set(const FeatureParameter& p,float value)
{
  if(!std::isfinite(value) || value<p.low || value>p.high ||
     ((p.kind!=K::scalar || p.id==P::samples || p.id==P::bounces || p.id==P::seed || p.id==P::rasterFrames || p.id==P::raySeed || p.id==P::rayFrames || p.id==P::queueCapacity || p.id==P::cacheSlots || p.id==P::block || p.id==P::raySamples || p.id==P::rayBounces) && std::floor(value)!=value))
    throw std::invalid_argument(std::string("Invalid parameter: ")+p.key);
  values[size_t(p.id)]=value;
}
void RenderSettings::set(std::string_view key,std::string_view value)
{
  for(auto& p:entries)
  {
    if(key!=p.key) continue;
    for(size_t i=0;i<p.choices.size();++i)
      if(value==p.choices[i]) return set(p,float(i));
    if(p.kind==K::toggle && (value=="true" || value=="false")) return set(p,float(value=="true"));
    float x{};
    auto result=std::from_chars(value.data(),value.data()+value.size(),x);
    if(result.ec!=std::errc{} || result.ptr!=value.data()+value.size())
      throw std::invalid_argument(std::string("Invalid value for ")+p.key);
    return set(p,x);
  }
  throw std::invalid_argument("Unknown feature: "+std::string(key));
}
RendererType RenderSettings::type() const { return types[int((*this)[P::pipeline])]; }
ScreenFeatures RenderSettings::screen() const
{
  const bool beauty=!(*this)[P::frontierAov] && !(*this)[P::debugView];
  if(reference() || hybrid()) return {.gtao=false,.ssr=false,
    .bloom=hybrid() && beauty && !(*this)[P::rayView] && bool((*this)[P::bloom]),.history=false};
  return {.gtao=bool((*this)[P::gtao]),.ssr=bool((*this)[P::ssr]),.bloom=!(*this)[P::frontierAov] && bool((*this)[P::bloom]),
          .history=!(*this)[P::frontierAov] && bool((*this)[P::taa])};
}
ScreenFeatures RenderSettings::residentScreen() const
{
  return type()==RendererType::frontier ? ScreenFeatures{} : screen();
}
const char* RenderSettings::modeName() const
{
  return reference()?"PathTracing":hybrid()?"HybridRT":type()==RendererType::frontier?"DiagnosticRaster":"Raster";
}
bool RenderSettings::samePipeline(const RenderSettings& other) const
{
  // Frontier owns a superset of screen resources. Changing its graph keeps
  // the GPU scene and the device alive, including across diagnostic raster.
  return type()==other.type() && residentScreen()==other.residentScreen() &&
         (*this)[P::lodPixels]==other[P::lodPixels] && (*this)[P::proxyPixels]==other[P::proxyPixels] &&
         (*this)[P::textureBudget]==other[P::textureBudget] && (*this)[P::texturePages]==other[P::texturePages] &&
         (*this)[P::geometryBudget]==other[P::geometryBudget] &&
         (*this)[P::vtStream]==other[P::vtStream] && (*this)[P::vtStorage]==other[P::vtStorage];
}
void RenderSettings::validate() const
{
  if(!rhi::isBackendAvailable(backendFor(type(),rhi::defaultBackend())))
    throw std::runtime_error(std::string(rendererName(type()))+" backend unavailable in this build");
  for(auto& p:entries)
    if(*p.pipeline && std::string_view(p.pipeline)!=rendererName(type()) && (*this)[p.id]!=p.initial)
      throw std::runtime_error(std::string(p.key)+" is only available on "+p.pipeline);
  if((*this)[P::vtStream] && (*this)[P::texturePages])
    throw std::runtime_error("Choose vt_stream or legacy vt_pages");
  if((*this)[P::occlusion] && type()==RendererType::hmobile)
    throw std::runtime_error("occlusion requires Mobile or Frontier");
  if((*this)[P::frontierAov] && (reference() || (*this)[P::debugView] || (*this)[P::rayView]))
    throw std::runtime_error("frontier_aov requires a real-time Frontier mode without debug_view or rt_view");
  if((*this)[P::cyclesLights] && !(reference() || hybrid()))
    throw std::runtime_error("cycles_lights requires Frontier PathTracing or HybridRT");
  if((*this)[P::tvb2] && (reference() || type()==RendererType::mobile))
    throw std::runtime_error("tvb2 requires Frontier DiagnosticRaster, HybridRT or HMobile");
  if((reference() || hybrid()) && (*this)[P::debugView]) throw std::runtime_error("Raster debug views require DiagnosticRaster");
  if((*this)[P::reflections] && !(*this)[P::rtgi]) throw std::runtime_error("Reflections require RTGI");
}
RendererSettings RenderSettings::apply(RenderParams& params) const
{
  auto& v=*this;
  auto& d=params.debugOptions;
  // Resolve the preset before the host's explicit controls, exactly once.
  if (type() == RendererType::mobile)
    applyMobileQuality(kDefaultMobileQuality, d);
  const auto features=screen();
  d.enableIBL=v[P::sky]>0;
  d.iblIntensity=v[P::sky];
  if(type()==RendererType::frontier){
    d.frontierAov=uint32_t(v[P::frontierAov]);
    d.frontierCyclesLights=bool(v[P::cyclesLights]);
    d.frontierSoftSun=!hybrid() && !reference() && bool(v[P::softSun]);
    d.referenceSkyYaw=glm::radians(v[P::skyYaw]);
  }
  d.enableGPUFrustumCulling=v[P::frustum];
  d.enableGPUOcclusionCulling=v[P::occlusion];
  d.enableGPUMeshletOcclusionCulling=type()==RendererType::frontier && v[P::occlusion];
  d.enablePointLights=v[P::pointLights];
  d.pointLightIntensityScale=v[P::power];
  params.lightSettings.shadowStrength=v[P::shadow];
  d.enableAO=features.gtao;
  d.aoRadius=v[P::radius];
  d.aoIntensity=v[P::intensity];
  d.enableSSR=features.ssr;
  d.ssrThickness=v[P::thickness];
  d.enablePostProcessing=true;
  d.enableAdaptiveExposure=false;
  d.enableTAA=features.history;
  d.upscalingMode=features.history?1:0;
  d.enableBloom=features.bloom;
  d.bloomIntensity=v[P::bloomPower];
  d.postExposure=v[P::exposure];
  d.colorSaturation=v[P::saturation];
  d.colorContrast=v[P::contrast];
  d.tonemapMode=int(v[P::tonemap]);
  const int mode=int(v[P::debugView]);
  d.iblDebugMode=mode>=1 && mode<=6?mode+4:0;
  d.showClusteredLightingHeatmap=mode==7;
  d.showVelocity=mode==8;
  if(type()==RendererType::hmobile)
  {
    if(mode>=10) d.iblDebugMode=mode+1;
    d.ddgiDebugVisualize=mode==9;
    // Preserve the original Near, Far and Both indices in saved projects.
    constexpr int cascadeSelection[]{0, 1, -2, 2, -1};
    d.ddgiDebugCascadeIndex=cascadeSelection[int(v[P::probeCascade])];
    d.flaxGIProbeVisualizationScale=v[P::probeBrightness];
    d.flaxGIDebugTelemetryEnabled=false;
    d.flaxGIDebugOverlayEnabled=false;
  }
  RendererSettings out;
  out.common={v[P::scale],features.history,features.bloom};
  switch(type())
  {
    case RendererType::mobile: out.pipeline=MobileSettings{bool(v[P::occlusion]),features.gtao,features.ssr,std::nullopt}; break;
    case RendererType::frontier: {
      FrontierSettings product{bool(v[P::clustered]),bool(v[P::atlas])};
      d.frontierLodPixels=v[P::lodPixels];
      product.tvb2=bool(v[P::tvb2]);
      product.materialBins=product.tvb2 && bool(v[P::materialBins]);
      product.hybrid={hybrid(),bool(v[P::restir]),bool(v[P::compact]),uint32_t(v[P::raySamples]),
        uint32_t(v[P::rayBounces]),v[P::rayDistance],v[P::rayBias],uint32_t(v[P::rayView]),
        bool(v[P::objectMotion]),bool(v[P::worldCache]),bool(v[P::adaptiveRays]),v[P::rayBudget],bool(v[P::rayUpscale]),v[P::resolutionBudget],bool(v[P::lightTree]),uint32_t(v[P::pathReuse]),bool(v[P::guiding]),bool(v[P::wavefront]),v[P::frameBudget],uint32_t(v[P::raySeed]),uint32_t(v[P::queueCapacity]),bool(v[P::rayDenoise]),uint32_t(v[P::cacheSlots]),
        bool(v[P::reuseTime]),bool(v[P::reuseSpace]),bool(v[P::reuseValidate]),uint32_t(v[P::shiftMapping])};
      out.pipeline=product;
      break;
    }
    case RendererType::hmobile: out.pipeline=HMobileSettings{bool(v[P::rtgi]),bool(v[P::reflections]),bool(v[P::rtao]),bool(v[P::direct]),bool(v[P::probeGI]),bool(v[P::probeMultiBounce]),bool(v[P::tvb2])}; break;
    default: throw std::logic_error("Missing pipeline");
  }
  return out;
}
}

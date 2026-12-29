#include "../../src/integration/RenderHost.h"
#include "../../src/integration/FrontierGeometryScene.h"
#include "../../src/scene/SceneAssetBuilder.h"
#include <SDL3/SDL.h>
#if defined(__APPLE__)
#include <objc/message.h>
#include <objc/runtime.h>
#endif
#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <stb_image_write.h>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <charconv>
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <fstream>
#include <filesystem>
#include <json.hpp>
#include <thread>
#include <vector>

using namespace demo::host;

namespace {
void printGeometry(const FrontierGeometry& archive) {
    auto s=archive.stats();
    std::cout<<nlohmann::json{{"version",archive.formatVersion},{"identity",archive.sourceId()},
        {"meshes",archive.meshes().size()},{"instances",archive.instances().size()},
        {"pages",archive.pages().size()},{"levels",s.levels},{"roots",s.roots},
        {"encoded",s.encoded},{"decoded",s.decoded},{"resident",s.rootBytes},
        {"triangles",s.triangles},{"rootTriangles",s.rootTriangles}}.dump()<<'\n';
}

// Replay absolute poses through the same RenderHost, including its real
// submission history. An independent Viewer invocation would reset motion.
struct Shot {
  glm::mat4 view{1};
  std::map<int,demo::RuntimeNodeUpdate> nodes;
  std::map<int,demo::RuntimeMaterialUpdate> materials;
  std::map<int,demo::SceneLight> lights;
  std::map<int,EvaluatedMesh> deformations;
  uint64_t cameraCut{};
  std::map<std::string,float> budgets;
  int width{},height{};

};
std::vector<Shot> readShots(const std::string& file,const RenderScene& scene,int width,int height)
{
  auto& model=scene.model;
  std::map<int,EvaluatedMesh> restPoses;
  std::ifstream input(file);
  auto list=nlohmann::json::parse(input);
  if(!list.is_array() || list.empty())throw std::runtime_error("Expected nonempty frame array");
  std::vector<Shot> result;
  uint64_t cameraCut=0;
  auto materials=model.materials;
  auto lights=model.lights;
  const auto nodeCount=model.nodes.size();
  const auto triple=[](const auto& value){
    const auto v=value.template get<std::vector<float>>();
    if(v.size()!=3 || !std::all_of(v.begin(),v.end(),[](float x){return std::isfinite(x) && x>=0;}))
      throw std::runtime_error("Expected three nonnegative color components");
    return glm::vec3(v[0],v[1],v[2]);
  };
  for(const auto& entry:list){
    Shot shot;
    for(auto key:{"vg_blas_mb","vg_resident_mb"})if(entry.contains(key))
      shot.budgets[key]=entry.at(key).get<float>();
    if(entry.contains("viewport")){
      const auto& size=entry.at("viewport");
      if(!size.is_array() || size.size()!=2 || !size[0].is_number_integer() || !size[1].is_number_integer())
        throw std::runtime_error("Expected viewport [width,height]");
      width=size[0].get<int>();height=size[1].get<int>();
      if(width<16 || height<16 || width>4096 || height>4096)
        throw std::runtime_error("Invalid viewport in sequence");
    }
    shot.width=width;shot.height=height;
    auto values=entry.at("camera").get<std::vector<float>>();
    if(values.size()!=16 || !std::all_of(values.begin(),values.end(),[](float v){return std::isfinite(v);}))
      throw std::runtime_error("Expected 16 finite column-major camera entries");
    glm::mat4 world(1);
    for(int i=0;i<16;++i)world[i/4][i%4]=values[i];
    if(std::abs(glm::determinant(world))<1e-8f)throw std::runtime_error("Singular camera");
    shot.view=glm::inverse(world);
    if(entry.contains("translations"))for(const auto& item:entry.at("translations")){
      auto id=item.at("node").get<int>();
      auto xyz=item.at("xyz").get<std::vector<float>>();
      if(id<0 || size_t(id)>=nodeCount || shot.nodes.contains(id) || xyz.size()!=3 ||
         !std::all_of(xyz.begin(),xyz.end(),[](float v){return std::isfinite(v);}))
        throw std::runtime_error("Invalid shot translation");
      auto& node=shot.nodes[id];
      node.node=uint32_t(id);
      node.translation=glm::vec3(xyz[0],xyz[1],xyz[2]);
    }
    if(entry.contains("rotations"))for(const auto& item:entry.at("rotations")){
      const int id=item.at("node").get<int>();
      auto q=item.at("xyzw").get<std::vector<float>>();
      if(id<0 || size_t(id)>=nodeCount || q.size()!=4 || shot.nodes[id].rotation)
        throw std::runtime_error("Invalid shot rotation");
      glm::quat rotation(q[3],q[0],q[1],q[2]);
      if(!std::isfinite(glm::length(rotation)) || glm::length(rotation)<1e-8f)
        throw std::runtime_error("Invalid shot quaternion");
      auto& node=shot.nodes[id];
      node.node=uint32_t(id);
      node.rotation=glm::normalize(rotation);
    }
    if(entry.contains("deformations"))for(const auto& item:entry.at("deformations")){
      const auto id=item.at("node").get<int>();
      if(id<0 || size_t(id)>=nodeCount || shot.deformations.contains(id) || model.nodes[id].meshCount!=1)
        throw std::runtime_error("Expected a single primitive for the deformed node");
      const auto& geometry=model.meshes.at(model.nodes[id].firstMeshIndex);
      const auto stretch=triple(item.at("stretch"));
      if(glm::any(glm::lessThan(stretch,glm::vec3(.001f))) ||
         geometry.positions.size()!=geometry.normals.size() || geometry.positions.size()%3)
        throw std::runtime_error("Invalid deformed mesh or stretch");
      auto& mesh=shot.deformations[id];
      if(scene.geometry && scene.geometry->streaming) {
        auto& base=restPoses[id];
        if(base.positions.empty())scene.geometry->restPose(model.nodes[id].firstMeshIndex,base.positions,base.normals);
        mesh=base;
      }else{
        mesh.positions=geometry.positions;
        mesh.normals=geometry.normals;
      }
      for(size_t v=0;v<mesh.positions.size();v+=3){
        glm::vec3 n;
        for(unsigned c=0;c<3;++c){
          mesh.positions[v+c]*=stretch[c];
          n[c]=mesh.normals[v+c]/stretch[c];
        }
        if(glm::dot(n,n)>0)n=glm::normalize(n);
        for(unsigned c=0;c<3;++c)mesh.normals[v+c]=n[c];
      }
    }
    if(entry.value("cut",false))++cameraCut;
    shot.cameraCut=cameraCut;
    if(entry.contains("lights"))for(const auto& item:entry.at("lights")){
      const auto node=item.at("node").get<int>();
      auto it=std::find_if(lights.begin(),lights.end(),[node](const auto& l){return l.nodeIndex==node;});
      if(it==lights.end() || shot.lights.contains(node))throw std::runtime_error("Invalid light node");
      // Scale the imported radiometric value. Authored units differ
      // between directional lights and exporter-specific local lights.
      if(item.contains("intensity_scale"))
        it->intensity=model.lights[size_t(it-lights.begin())].intensity*item.at("intensity_scale").get<float>();
      if(!std::isfinite(it->intensity) || it->intensity<0)throw std::runtime_error("Invalid shot intensity");
      if(item.contains("color"))it->color=triple(item.at("color"));
      shot.lights[node]=*it;
    }
    if(entry.contains("materials"))for(const auto& item:entry.at("materials")){
      const auto id=item.at("material").get<int>();
      if(id<0 || size_t(id)>=materials.size() || shot.materials.contains(id))
        throw std::runtime_error("Invalid shot material");
      auto& src=materials[id];
      if(item.contains("base_color"))
        src.baseColorFactor=glm::vec4(triple(item.at("base_color")),src.baseColorFactor.w);
      auto& m=shot.materials[id];
      m.material=uint32_t(id);m.baseColor=src.baseColorFactor;
      m.metallic=src.metallicFactor;m.roughness=src.roughnessFactor;
      if(item.contains("emissive"))m.emissive=triple(item.at("emissive"));
    }
    result.push_back(std::move(shot));
  }
  return result;
}
void applyShot(Frame& frame, const Shot& shot, size_t index)
{
  frame.projection[0][0]=frame.projection[1][1]*float(shot.height)/shot.width;
  frame.view=shot.view;
  frame.nodes=shot.nodes;
  frame.materials=shot.materials;
  frame.lights=shot.lights;
  frame.deformations=shot.deformations;
  frame.cameraCutSerial=shot.cameraCut;
  frame.time=float(index)/60;
  for(auto& p:catalog())
    if(auto it=shot.budgets.find(p.key);it!=shot.budgets.end())frame.settings.set(p,it->second);
}
std::string numbered(const std::string& path,size_t index){
  if(path.empty())return {};
  auto p=std::filesystem::path(path);
  return p.replace_extension("."+std::to_string(index)+p.extension().string()).string();
}
int dimension(std::string_view arg){
  int value=0;
  const auto end=arg.data()+arg.size();
  auto parsed=std::from_chars(arg.data(),end,value);
  if(parsed.ec!=std::errc{} || parsed.ptr!=end || value<16 || value>16384)
    throw std::runtime_error("Expected --extent WIDTHxHEIGHT in [16,16384]");
  return value;
}
struct Window {
  SDL_Window* handle{};
  Window(int width,int height,bool native)
  {
    if(!SDL_Init(SDL_INIT_VIDEO)) throw std::runtime_error(SDL_GetError());
    handle=SDL_CreateWindow(native?"MGIP Frontier Native":"MGIP Viewer",width,height,
                            native?SDL_WINDOW_METAL:SDL_WINDOW_RESIZABLE);
    if(!handle) throw std::runtime_error(SDL_GetError());
  }
  ~Window(){ SDL_DestroyWindow(handle); SDL_Quit(); }
  void display(std::vector<uint8_t>& pixels,const std::string& title)
  {
    auto* target=SDL_GetWindowSurface(handle);
    if(!target) throw std::runtime_error(SDL_GetError());
    auto* src=SDL_CreateSurfaceFrom(960,540,SDL_PIXELFORMAT_RGBA32,pixels.data(),960*4);
    if(!src) throw std::runtime_error(SDL_GetError());
    SDL_SetSurfaceBlendMode(src,SDL_BLENDMODE_NONE);
    bool ok=SDL_BlitSurfaceScaled(src,nullptr,target,nullptr,SDL_SCALEMODE_LINEAR);
    SDL_DestroySurface(src);
    if(!ok || !SDL_UpdateWindowSurface(handle)) throw std::runtime_error(SDL_GetError());
    SDL_SetWindowTitle(handle,title.c_str());
  }
};
}

int main(int argc,char** argv)
{
  try
  {
    if(argc<2 || std::string_view(argv[1])=="--help")
    {
      std::cout<<"MGIPViewer scene.gltf --build-geometry pages.fvg [--scene-data model.fscene] | --check-geometry pages.fvg\n"
                 "MGIPViewer model.fscene --geometry pages.fvg [--geometry-cut roots|full|stream] [--page-order SEED]\n"
                 "MGIPViewer --list | scene.gltf [--output frame.png] [--extent WIDTHxHEIGHT] [--scene-camera --sequence poses.json] [--benchmark-seconds N] [--present-frames N | --native-present N [--interpolate]] [key=value ...]\n"
                 "MGIPViewer --list | scene.gltf [--bistro-quality] [--scene-camera] [--frontier-matrix folder | --output frame.png] [--hdr frame.exr] [--benchmark-seconds N] [key=value ...]\n"
                 "Drag to orbit, wheel to zoom, D to cycle debug views, Esc to exit\n";
      return argc<2?1:0;
    }
    if(std::string_view(argv[1])=="--list") { std::cout<<schema()<<'\n'; return 0; }
    if(std::string_view(argv[1])=="--check-geometry") {
      if(argc!=3)throw std::runtime_error("--check-geometry needs an archive");
      auto file=FrontierGeometry::open(std::filesystem::path(argv[2]));
      file.verify();
      printGeometry(file);
      return 0;
    }
    if((argc==4 || (argc==6 && std::string_view(argv[4])=="--scene-data")) &&
       std::string_view(argv[2])=="--build-geometry") {
      demo::GltfModel model;
      demo::GltfLoader loader;
      if(!loader.load(argv[1],model))throw std::runtime_error(loader.getLastError());
      auto asset=demo::SceneAssetBuilder::build(model,{.buildMeshlets=true});
      // Lock exact topology for skeletal input in the archive. During
      // playback pages contain evaluated vertices, not Android skin
      // buffers. The stream pose invalidates all affected CSM layers.
      for(size_t i=0;i<asset.meshes.size();++i)
        asset.meshes[i].skinned=!model.meshes.at(i).skin.joints.empty();
      auto file=FrontierGeometry::build(asset,std::filesystem::path(argv[3]));
      if(argc==6)FrontierGeometryScene::save(argv[5],file,model);
      printGeometry(file);
      return 0;
    }
    RenderSettings settings;
    std::string output, linearOutput, sequence, geometry, cut;
    uint32_t pageOrder=0;
    int width=960,height=540;
    std::filesystem::path matrixFolder;
    bool sceneCamera=false;
    bool once=false;
    int presentFrames=0,presented=0;
    bool native=false,interpolate=false;
    uint64_t previousPresent=0;
    int benchmarkSeconds=0;
    std::vector<std::string_view> overrides;
    for(int i=2;i<argc;++i)
    {
      std::string_view arg=argv[i];
      if(arg=="--geometry" && i+1<argc){geometry=argv[++i];continue;}
      if(arg=="--geometry-cut" && i+1<argc){cut=argv[++i];continue;}
      if(arg=="--page-order" && i+1<argc){
        std::string_view value(argv[++i]);
        auto r=std::from_chars(value.data(),value.data()+value.size(),pageOrder);
        if(r.ec!=std::errc{} || r.ptr!=value.data()+value.size())
          throw std::runtime_error("Expected an unsigned page order seed");
        continue;
      }
      if(arg=="--sequence" && i+1<argc) {sequence=argv[++i];continue;}
      if(arg=="--extent" && i+1<argc){
        std::string_view size(argv[++i]);
        auto sep=size.find('x');
        if(sep==size.npos)throw std::runtime_error("Expected --extent WIDTHxHEIGHT");
        width=dimension(size.substr(0,sep));
        height=dimension(size.substr(sep+1));
        continue;
      }
      if(arg=="--bistro-quality") {settings.applyBistroQuality();continue;}
      if(arg=="--frontier-matrix" && i+1<argc) {
        matrixFolder=argv[++i];
        if(matrixFolder.empty()) throw std::runtime_error("Missing matrix output folder");
        settings.set("pipeline","Frontier");
        settings.set("frustum","1");
        continue;
      }
      if(arg=="--scene-camera") {sceneCamera=true;continue;}
      if(arg=="--hdr" && i+1<argc) {linearOutput=argv[++i];continue;}
      if(arg=="--benchmark-seconds" && i+1<argc) {
        size_t consumed{};
        const std::string value=argv[++i];
        benchmarkSeconds=std::stoi(value,&consumed);
        if(consumed!=value.size() || benchmarkSeconds<1 || benchmarkSeconds>86400)
          throw std::runtime_error("Benchmark duration must be between 1 and 86400 seconds");
        continue;
      }
      if(arg=="--interpolate"){interpolate=true;continue;}
      if((arg=="--present-frames" || arg=="--native-present") && i+1<argc){
        if(presentFrames) throw std::runtime_error("Only one presentation mode can be selected");
        native=arg=="--native-present";
        const std::string_view value=argv[++i];
        auto number=std::from_chars(value.data(),value.data()+value.size(),presentFrames);
        if(number.ec!=std::errc{} || number.ptr!=value.data()+value.size() || presentFrames<=0)
          throw std::runtime_error("Expected a positive presentation count");
        continue;
      }
      if(arg=="--once") {once=true; continue;}
      if(arg=="--output" && i+1<argc) {output=argv[++i]; continue;}
      overrides.push_back(arg);
    }
    // Explicit controls always win, including those before the preset.
    for(auto arg:overrides)
    {
      auto split=arg.find('=');
      if(split==arg.npos) throw std::runtime_error("Expected key=value");
      settings.set(arg.substr(0,split),arg.substr(split+1));
    }
    // Alternate lighting paths so every capture resets its incompatible
    // histories. The fifth capture checks the original path after the round trip.
    const auto setMatrixStep=[&](int step){
      settings.set("frontier_mode",step%2?"HybridRT":"DiagnosticRaster");
      settings.set("tvb2",step==2 || step==3?"1":"0");
      const auto& aov=catalog()[size_t(Parameter::frontierAov)];
      const std::string stem=std::string(settings.modeName())+"-"+(settings[Parameter::tvb2]?"1":"0")+
          "-"+aov.choices[size_t(settings[Parameter::frontierAov])]+(step==4?"-return":"");
      output=(matrixFolder/(stem+".png")).string();
      linearOutput=(matrixFolder/(stem+".exr")).string();
    };
    if(!matrixFolder.empty()){
      if(!sequence.empty() || !output.empty() || !linearOutput.empty() || once || benchmarkSeconds ||
         settings.type()!=demo::RendererType::frontier || settings.reference() ||
         settings[Parameter::debugView] || settings[Parameter::rayView] || !settings[Parameter::frustum])
        throw std::runtime_error("--frontier-matrix requires realtime Frontier, frustum culling and no other output option");
      setMatrixStep(0);
    }
    settings.validate();
    if(!sequence.empty() && (!sceneCamera || (output.empty() && !native) || benchmarkSeconds))
      throw std::runtime_error("--sequence needs --scene-camera and --output or --native-present without benchmark");
    if(presentFrames && (!output.empty() || once || !settings.hybrid()))
      throw std::runtime_error("Measured presentation needs a HybridRT window without --once");
    if(native && (!sceneCamera || width>4096 || height>4096))
      throw std::runtime_error("--native-present needs --scene-camera with dimensions up to 4096");
#ifndef __APPLE__
    if(native)throw std::runtime_error("Native display timestamps require Metal");
#endif
    if(interpolate && (!native || !settings[Parameter::rayUpscale] || !settings[Parameter::rayDenoise] ||
       settings[Parameter::scale]>=1 || settings[Parameter::rayView]!=0))
      throw std::runtime_error("--interpolate needs native HybridRT Beauty with rt_upscale=1 rt_denoise=1 scale<1");
    if(output.empty() && !native && (width!=960 || height!=540))
      throw std::runtime_error("--extent requires --output or --native-present");
    if(benchmarkSeconds && (output.empty() || settings.type()!=demo::RendererType::frontier ||
                            settings.reference()))
      throw std::runtime_error("--benchmark-seconds requires realtime Frontier and --output");
    if(!linearOutput.empty() && !linearOutput.ends_with(".pfm") && !linearOutput.ends_with(".exr"))
      throw std::runtime_error("Expected a .pfm or .exr linear HDR path");
    if(!linearOutput.empty() && (settings.type()!=demo::RendererType::frontier || output.empty() || linearOutput==output))
      throw std::runtime_error("--hdr requires Frontier with a separate --output preview");
    auto scene=std::make_unique<RenderScene>();
    if(!geometry.empty()) {
      scene->geometry=FrontierGeometryScene::load(scene->model,argv[1],geometry,cut.empty()?"roots":cut,pageOrder);
    } else {
      if(!cut.empty() || pageOrder)throw std::runtime_error("Expected --geometry");
      demo::GltfLoader loader;
      if(!loader.load(argv[1],scene->model)) throw std::runtime_error(loader.getLastError());
    }
    glm::vec3 low(1e30f),high(-1e30f);
    for(auto& mesh:scene->model.meshes)
      for(size_t i=0;i+2<mesh.positions.size();i+=3)
      {
        auto p=glm::vec3(mesh.transform*glm::vec4(mesh.positions[i],mesh.positions[i+1],mesh.positions[i+2],1));
        low=glm::min(low,p);
        high=glm::max(high,p);
      }
    if(low.x>high.x) throw std::runtime_error("No geometry");
    auto center=(low+high)*0.5f;
    float size=std::max(0.1f,glm::length(high-low));
    float distance=size*1.1f,yaw=0.6f,pitch=0.45f;
    glm::mat4 authoredView(1), authoredProjection(1);
    if(sceneCamera)
    {
      if(scene->model.cameras.empty()) throw std::runtime_error("No scene camera");
      const auto& camera=scene->model.cameras.front();
      if(camera.nodeIndex<0 || camera.type!=demo::SceneCameraType::perspective)
        throw std::runtime_error("Expected a perspective camera node");
      authoredView=glm::inverse(scene->model.nodes.at(camera.nodeIndex).worldTransform);
      authoredProjection=glm::perspectiveRH_NO(camera.verticalFieldOfViewRadians,float(width)/float(height),
        camera.nearPlane,camera.farPlane>camera.nearPlane?camera.farPlane:size*100);
    }
    if(!matrixFolder.empty()) std::filesystem::create_directories(matrixFolder);
    std::unique_ptr<Window> window;
    const auto shots=sequence.empty()?std::vector<Shot>{}:readShots(sequence,*scene,width,height);
    if(native && !shots.empty() && (shots.size()!=size_t(presentFrames) ||
       std::any_of(shots.begin(),shots.end(),[&](auto& s){return s.width!=width || s.height!=height;})))
      throw std::runtime_error("Native playback needs one fixed-size shot per presentation");
    if(output.empty()) window=std::make_unique<Window>(width,height,native);
    if(native) {
#if defined(__APPLE__)
      // Expose just this test window for targeted compositor captures.
      auto* cocoa=static_cast<id>(SDL_GetPointerProperty(SDL_GetWindowProperties(window->handle),
                                                        SDL_PROP_WINDOW_COCOA_WINDOW_POINTER,nullptr));
      if(cocoa) {
        auto number=reinterpret_cast<long (*)(id,SEL)>(objc_msgSend)(cocoa,sel_registerName("windowNumber"));
        std::fprintf(stderr,"[FrontierWindow] number=%ld\n",number);
      }
#endif
      int revision=0;
      bool occluded=false;
      auto next=[&]() -> Frame {
        if(revision==presentFrames)return {};
        SDL_Event event{};
        while(SDL_PollEvent(&event))
          if(event.type==SDL_EVENT_QUIT || event.type==SDL_EVENT_WINDOW_CLOSE_REQUESTED ||
             (event.type==SDL_EVENT_KEY_DOWN && event.key.key==SDLK_ESCAPE))
            throw std::runtime_error("Window playback interrupted");
        bool hidden=(SDL_GetWindowFlags(window->handle)&SDL_WINDOW_OCCLUDED)!=0;
        if(!revision || hidden!=occluded)
          std::fprintf(stderr,"[FrontierVisibility] frame=%d occluded=%d\n",revision,int(hidden));
        occluded=hidden;
        Frame request{};
        request.scene=std::move(scene);
        request.settings=settings;
        request.view=authoredView;
        request.projection=authoredProjection;
        request.time=float(revision)/60;
        if(!shots.empty())applyShot(request,shots[revision],revision);
        request.revision=++revision;
        return request;
      };
      auto report=[](const std::string& stats){std::cout<<stats<<'\n';};
      RenderHost::present(width,height,{window->handle,interpolate,next,report});
      return 0;
    }
    const auto baseOutput=output, baseLinear=linearOutput;
    size_t shot=0;
    RenderHost host(width,height);
    host.staging.scene=std::move(scene);
    std::vector<uint8_t> pixels(size_t(width)*height*4);
    glm::mat4 capturedView{1}, capturedProjection{1};
    int revision=0,shown=0;
    bool dirty=true, paused=false, restart=false, converged=false;
    for(;;)
    {
      if(window)
      {
        SDL_Event event{};
        while(SDL_PollEvent(&event))
        {
          if(event.type==SDL_EVENT_QUIT || (event.type==SDL_EVENT_KEY_DOWN && event.key.key==SDLK_ESCAPE)) return 0;
          if(event.type==SDL_EVENT_MOUSE_MOTION && (event.motion.state&SDL_BUTTON_LMASK))
          {
            yaw-=event.motion.xrel*0.006f;
            pitch=std::clamp(pitch+event.motion.yrel*0.006f,-1.5f,1.5f);
            dirty=true;
          }
          if(event.type==SDL_EVENT_MOUSE_WHEEL)
          {
            distance=std::clamp(distance*std::exp(-event.wheel.y*0.1f),size*0.01f,size*5.f);
            dirty=true;
          }
          if(settings.reference() && event.type==SDL_EVENT_KEY_DOWN && !event.key.repeat)
          {
            if(event.key.key==SDLK_SPACE) paused=!paused;
            if(event.key.key==SDLK_R) { restart=true; dirty=true; paused=false; }
          }
          if(!settings.reference() && !settings.hybrid() && event.type==SDL_EVENT_KEY_DOWN && event.key.key==SDLK_D)
          {
            auto& mode=catalog()[size_t(Parameter::debugView)];
            settings.set(mode,float((int(settings[mode.id])+1)%int(mode.choices.size())));
            dirty=true;
          }
          if(event.type==SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED || event.type==SDL_EVENT_WINDOW_EXPOSED)
            dirty=true;
        }
      }
      if(window && settings.reference() && !paused && !converged && !settings[Parameter::aov] && shown==revision) dirty=true;
      // In measured presentation mode a resize/expose event must not
      // supersede a submitted frame before its first window update.
      if(dirty && !paused && (!presentFrames || shown==revision))
      {
        auto direction=glm::vec3(std::sin(yaw)*std::cos(pitch),std::sin(pitch),std::cos(yaw)*std::cos(pitch));
        host.staging.view=glm::lookAt(center+direction*distance,center,glm::vec3(0,1,0));
        host.staging.projection=glm::perspectiveRH_NO(glm::radians(52.f),float(width)/float(height),size*0.0001f,size*10);
        host.staging.settings=settings;
        if(sceneCamera) { host.staging.view=authoredView; host.staging.projection=authoredProjection; }
        if(!shots.empty()){
          width=shots[shot].width;height=shots[shot].height;
          pixels.resize(size_t(width)*height*4);
          host.staging.viewportWidth=width;host.staging.viewportHeight=height;
          applyShot(host.staging,shots[shot],shot);
          output=numbered(baseOutput,shot);
          linearOutput=numbered(baseLinear,shot);
        }
        host.staging.linearOutput=linearOutput;
        host.staging.benchmarkSeconds=benchmarkSeconds;
        host.staging.progressive=window && settings.reference();
        host.staging.restartReference=restart;
        restart=false;
        host.staging.revision=++revision;
        capturedView=host.staging.view;
        capturedProjection=host.staging.projection;
        host.submit();
        dirty=false;
      }
      if(int rev=host.poll(shown,pixels))
      {
        shown=rev;
        auto stats=host.statistics();
        if(window)
        {
          if(settings.reference()) converged=nlohmann::json::parse(stats).at("converged").get<bool>();
          const auto before=SDL_GetTicksNS();
          window->display(pixels,settings[Parameter::stats]?stats:"MGIP Viewer");
          const auto after=SDL_GetTicksNS();
          if(presentFrames || std::getenv("MGIP_FRONTIER_TIMELINE")){
            const auto id=nlohmann::json::parse(stats).at("timeline_frame").get<int64_t>();
            std::fprintf(stderr,"[FrontierPresent] frame=%lld revision=%d number=%d update_ns=%llu interval_ns=%llu\n",
                static_cast<long long>(id),shown,presented,static_cast<unsigned long long>(after-before),
                static_cast<unsigned long long>(previousPresent?after-previousPresent:0));
          }
          previousPresent=after;
          if(presentFrames){
            if(++presented>=presentFrames){std::cout<<stats<<'\n';return 0;}
            dirty=true;
          }
          if(once && (!settings.reference() || converged || settings[Parameter::aov])) {std::cout<<stats<<'\n';return 0;}
        }
        else
        {
          if(!stbi_write_png(output.c_str(),width,height,4,pixels.data(),width*4))
            throw std::runtime_error("Could not write PNG");
          auto manifest=nlohmann::json::parse(stats);
          manifest["scene"]=argv[1];
          if(!shots.empty())manifest["sequence_frame"]=shot;
          manifest["camera"]=sceneCamera?"scene":"orbit";
          manifest["view_column_major"]=nlohmann::json::array();
          for(int c=0;c<4;++c) for(int r=0;r<4;++r) manifest["view_column_major"].push_back(capturedView[c][r]);
          manifest["projection_column_major"]=nlohmann::json::array();
          for(int c=0;c<4;++c) for(int r=0;r<4;++r) manifest["projection_column_major"].push_back(capturedProjection[c][r]);
          manifest["environment_intensity"]=settings[Parameter::sky];
          manifest["environment_yaw_degrees"]=settings[Parameter::skyYaw];
          if (settings.reference()) {
            if (const char* terms=std::getenv("MGIP_REF_TERMS"))
              manifest["pt_diagnostic_terms"]=std::max(0,std::atoi(terms));
          }
          manifest["exposure"]=settings[Parameter::exposure];
          manifest["tonemap"]=catalog()[size_t(Parameter::tonemap)].choices[size_t(settings[Parameter::tonemap])];
          manifest["bloom_requested"]=bool(settings[Parameter::bloom]);
          manifest["taa_requested"]=bool(settings[Parameter::taa]);
          if(!linearOutput.empty())
          {
            manifest["linear_format"]=linearOutput.ends_with(".exr")?"RGB HALF OpenEXR":"RGB float32 PFM from RGBA16F";
            const auto& outputMode=catalog()[size_t(Parameter::aov)];
            manifest["channel"]=outputMode.choices[size_t(settings[Parameter::aov])];
            manifest["color_space"]=settings[Parameter::aov]==9 ? "BSDF diagnostic data" :
              settings[Parameter::aov]?"linear primary hit data":"scene-linear sRGB";
            manifest["max_bounces"]=uint32_t(settings[Parameter::bounces]);
            manifest["target_spp"]=uint32_t(settings[Parameter::samples]);
            manifest["seed"]=uint32_t(settings[Parameter::seed]);
            manifest["samples_per_dispatch"]=uint32_t(settings[Parameter::block]);
            manifest["denoised"]=false;
            if(settings.hybrid()){
              const auto index=size_t(settings[Parameter::rayView]);
              manifest["channel"]=catalog()[size_t(Parameter::rayView)].choices[index];
              manifest["denoised"]=bool(settings[Parameter::rayDenoise]) && (index==0 || index==12 || index==13);
              if((index>=5 && index<=11) || (index>=15 && index<=34)) manifest["color_space"]="guide data";
              manifest["ray_bias"]=settings[Parameter::rayBias];
              manifest["ray_distance"]=settings[Parameter::rayDistance];
              manifest["rays_per_lobe"]=int(settings[Parameter::raySamples]);
              manifest["max_bounces"]=int(settings[Parameter::rayBounces]);
              manifest["restir"]=bool(settings[Parameter::restir]);
              manifest["compact"]=bool(settings[Parameter::compact]);
              for(auto key:{"seed","target_spp","samples_per_dispatch"}) manifest.erase(key);
            }
            if(!settings.reference()){
              const auto aov=size_t(settings[Parameter::frontierAov]);
              if(!settings.hybrid() || aov){
                manifest["channel"]=catalog()[size_t(Parameter::frontierAov)].choices[aov];
                manifest["color_space"]=(aov>=5 && aov<=9) || aov>=13 ? "guide data" : "scene-linear sRGB";
                manifest["denoised"]=false;
                if(aov==9) manifest["units"]="positive view-space distance";
                if(aov==13) manifest["units"]="current UV minus previous UV";
              }
              if(!settings.hybrid()){
                for(auto key:{"seed","target_spp","samples_per_dispatch","max_bounces"}) manifest.erase(key);
                const auto view=size_t(settings[Parameter::debugView]);
                if(view){
                  manifest["channel"]=catalog()[size_t(Parameter::debugView)].choices[view];
                  manifest["color_space"]="raster debug preview";
                }
              }
              const auto active=settings.screen();
              manifest["taa"]=active.history;
              manifest["bloom"]=active.bloom;
              manifest["gtao"]=active.gtao;
              manifest["ssr"]=active.ssr;
            }
            manifest["point_power"]=settings[Parameter::power];
            manifest["exposure"]=settings[Parameter::exposure];
            std::ofstream file(linearOutput+".json");
            if(!(file<<manifest.dump(2))) throw std::runtime_error("Cannot write HDR manifest");
          }
          else if(!settings.reference() && !settings.hybrid())
          {
            manifest["channel"]=catalog()[size_t(Parameter::debugView)].choices[size_t(settings[Parameter::debugView])];
            manifest["color_space"]="display-referred RGB";
            stats=manifest.dump();
          }
          // Keep a complete JSON frame together when stderr tracing is enabled.
          std::cout<<stats<<std::endl;
          if(matrixFolder.empty()){if(++shot>=shots.size())return 0;}
          else {if(shown==5)return 0; setMatrixStep(shown);}
          dirty=true;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  catch(const std::exception& e) { std::cerr<<e.what()<<'\n';return 1; }
}

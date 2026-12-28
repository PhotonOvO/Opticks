#include "../../src/integration/RenderHost.h"
#include <SDL3/SDL.h>
#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <stb_image_write.h>
#include <chrono>
#include <algorithm>
#include <iostream>
#include <fstream>
#include <filesystem>
#include <json.hpp>
#include <thread>
#include <vector>

using namespace demo::host;

namespace {
struct Window {
  SDL_Window* handle{};
  Window()
  {
    if(!SDL_Init(SDL_INIT_VIDEO)) throw std::runtime_error(SDL_GetError());
    handle=SDL_CreateWindow("MGIP Viewer",960,540,SDL_WINDOW_RESIZABLE);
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
      std::cout<<"MGIPViewer --list | scene.gltf [--bistro-quality] [--scene-camera] [--frontier-matrix folder | --output frame.png] [--hdr frame.exr] [--benchmark-seconds N] [key=value ...]\n"
                 "Drag to orbit, wheel to zoom, D to cycle debug views, Esc to exit\n";
      return argc<2?1:0;
    }
    if(std::string_view(argv[1])=="--list") { std::cout<<schema()<<'\n'; return 0; }
    RenderSettings settings;
    std::string output, linearOutput;
    std::filesystem::path matrixFolder;
    bool sceneCamera=false;
    bool once=false;
    int benchmarkSeconds=0;
    std::vector<std::string_view> overrides;
    for(int i=2;i<argc;++i)
    {
      std::string_view arg=argv[i];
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
      if(!output.empty() || !linearOutput.empty() || once || benchmarkSeconds ||
         settings.type()!=demo::RendererType::frontier || settings.reference() ||
         settings[Parameter::debugView] || settings[Parameter::rayView] || !settings[Parameter::frustum])
        throw std::runtime_error("--frontier-matrix requires realtime Frontier, frustum culling and no other output option");
      setMatrixStep(0);
    }
    settings.validate();
    if(benchmarkSeconds && (output.empty() || settings.type()!=demo::RendererType::frontier ||
                            settings.reference()))
      throw std::runtime_error("--benchmark-seconds requires realtime Frontier and --output");
    if(!linearOutput.empty() && !linearOutput.ends_with(".pfm") && !linearOutput.ends_with(".exr"))
      throw std::runtime_error("Expected a .pfm or .exr linear HDR path");
    if(!linearOutput.empty() && (settings.type()!=demo::RendererType::frontier || output.empty() || linearOutput==output))
      throw std::runtime_error("--hdr requires Frontier with a separate --output preview");
    auto scene=std::make_unique<RenderScene>();
    demo::GltfLoader loader;
    if(!loader.load(argv[1],scene->model)) throw std::runtime_error(loader.getLastError());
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
      authoredProjection=glm::perspectiveRH_NO(camera.verticalFieldOfViewRadians,960.f/540.f,
        camera.nearPlane,camera.farPlane>camera.nearPlane?camera.farPlane:size*100);
    }
    if(!matrixFolder.empty()) std::filesystem::create_directories(matrixFolder);
    std::unique_ptr<Window> window;
    if(output.empty()) window=std::make_unique<Window>();
    RenderHost host(960,540);
    host.staging.scene=std::move(scene);
    std::vector<uint8_t> pixels(960*540*4);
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
      if(dirty && !paused)
      {
        auto direction=glm::vec3(std::sin(yaw)*std::cos(pitch),std::sin(pitch),std::cos(yaw)*std::cos(pitch));
        host.staging.view=glm::lookAt(center+direction*distance,center,glm::vec3(0,1,0));
        host.staging.projection=glm::perspectiveRH_NO(glm::radians(52.f),960.f/540.f,size*0.0001f,size*10);
        if(sceneCamera) { host.staging.view=authoredView; host.staging.projection=authoredProjection; }
        host.staging.linearOutput=linearOutput;
        host.staging.benchmarkSeconds=benchmarkSeconds;
        host.staging.progressive=window && settings.reference();
        host.staging.restartReference=restart;
        restart=false;
        host.staging.revision=++revision;
        host.staging.settings=settings;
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
          window->display(pixels,settings[Parameter::stats]?stats:"MGIP Viewer");
          if(once && (!settings.reference() || converged || settings[Parameter::aov])) {std::cout<<stats<<'\n';return 0;}
        }
        else
        {
          if(!stbi_write_png(output.c_str(),960,540,4,pixels.data(),960*4))
            throw std::runtime_error("Could not write PNG");
          if(!linearOutput.empty())
          {
            auto manifest=nlohmann::json::parse(stats);
            manifest["scene"]=argv[1];
            manifest["camera"]=sceneCamera?"scene":"orbit";
            manifest["linear_format"]=linearOutput.ends_with(".exr")?"RGB HALF OpenEXR":"RGB float32 PFM from RGBA16F";
            const auto& outputMode=catalog()[size_t(Parameter::aov)];
            manifest["channel"]=outputMode.choices[size_t(settings[Parameter::aov])];
            manifest["color_space"]=settings[Parameter::aov]?"linear primary hit data":"scene-linear sRGB";
            manifest["view_column_major"]=nlohmann::json::array();
            for(int c=0;c<4;++c) for(int r=0;r<4;++r) manifest["view_column_major"].push_back(capturedView[c][r]);
            manifest["projection_column_major"]=nlohmann::json::array();
            for(int c=0;c<4;++c) for(int r=0;r<4;++r) manifest["projection_column_major"].push_back(capturedProjection[c][r]);
            manifest["max_bounces"]=uint32_t(settings[Parameter::bounces]);
            manifest["target_spp"]=uint32_t(settings[Parameter::samples]);
            manifest["seed"]=uint32_t(settings[Parameter::seed]);
            manifest["samples_per_dispatch"]=uint32_t(settings[Parameter::block]);
            manifest["environment_intensity"]=settings[Parameter::sky];
            manifest["environment_yaw_degrees"]=settings[Parameter::skyYaw];
            manifest["denoised"]=false;
            if(settings.hybrid()){
              const auto index=size_t(settings[Parameter::rayView]);
              manifest["channel"]=catalog()[size_t(Parameter::rayView)].choices[index];
              manifest["denoised"]=index==0 || index==12 || index==13;
              if(index>=5 && index<=11 || index==15 || index==16) manifest["color_space"]="guide data";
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
          std::cout<<stats<<'\n';
          if(matrixFolder.empty() || shown==5) return 0;
          setMatrixStep(shown);
          dirty=true;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  catch(const std::exception& e) { std::cerr<<e.what()<<'\n';return 1; }
}

#pragma once
#include "FeatureCatalog.h"
#include "../loader/GltfLoader.h"
#include "../scene/RuntimeSceneUpdate.h"
#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace demo::host {
// CPU projection owned by the submission. No host or editor pointers.
struct FrontierGeometryScene;
struct RenderScene {
  GltfModel model;
  std::shared_ptr<FrontierGeometryScene> geometry;
  std::vector<std::string> paths;
  std::map<int,std::vector<uint8_t>> packed;
};
struct EvaluatedMesh { std::vector<float> positions, normals; };
struct Frame {
  std::map<int,EvaluatedMesh> deformations;
  std::unique_ptr<RenderScene> scene;
  std::map<int,RuntimeNodeUpdate> nodes;
  std::map<int,RuntimeMaterialUpdate> materials;
  std::map<int,SceneLight> lights;
  glm::mat4 view{1}, projection{1};
  float time{};
  uint64_t cameraCutSerial{};
  uint32_t viewportWidth{},viewportHeight{};
  int revision{};
  RenderSettings settings;
  std::string linearOutput;
  int benchmarkSeconds{};
  bool interactiveViewport{};
  bool progressive{};
  bool restartReference{};
};
class RenderHost {
public:
  RenderHost(int width,int height);
  ~RenderHost();
  RenderHost(const RenderHost&)=delete;
  RenderHost& operator=(const RenderHost&)=delete;
  // Run synchronously on the SDL main thread. Each request produces
  // one swapchain submission. Revision zero ends the playback.
  struct WindowPlayback {
    void* window{};
    bool interpolate{};
    std::function<Frame()> next;
    std::function<void(const std::string&)> report;
  };
  static void present(int width, int height, const WindowPlayback& playback);

  Frame staging;
  void submit();
  int poll(int after, std::span<uint8_t> pixels);
  std::string statistics() const;
private:
  struct Worker;
  std::unique_ptr<Worker> worker;
};
}

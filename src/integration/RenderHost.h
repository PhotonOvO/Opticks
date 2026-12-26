#pragma once
#include "FeatureCatalog.h"
#include "../loader/GltfLoader.h"
#include "../scene/RuntimeSceneUpdate.h"
#include <map>
#include <memory>
#include <vector>

namespace demo::host {
// CPU projection owned by the submission. No host or editor pointers.
struct RenderScene {
  GltfModel model;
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
  Frame staging;
  void submit();
  int poll(int after, std::span<uint8_t> pixels);
  std::string statistics() const;
private:
  struct Worker;
  std::unique_ptr<Worker> worker;
};
}

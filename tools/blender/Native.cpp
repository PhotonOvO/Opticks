#include "../../src/integration/RenderHost.h"
#include <glm/gtc/type_ptr.hpp>
#include <algorithm>

using namespace demo::host;
using Viewport = RenderHost;
namespace {
// Blender exports flat world transforms. Rotate the world basis once, keeping
// mesh-local data, local light axes and camera projection unchanged.
const glm::mat3 blenderToRender(
    glm::vec3(1, 0, 0), glm::vec3(0, 0, -1), glm::vec3(0, 1, 0));

demo::RuntimeNodeUpdate pose(int index, const float* p)
{
  const auto rotation = glm::quat_cast(blenderToRender) * glm::quat(p[6], p[3], p[4], p[5]);
  return {uint32_t(index), 0, blenderToRender * glm::make_vec3(p), rotation, glm::make_vec3(p+7)};
}

thread_local std::string lastError;
template<typename F> int checked(F f) noexcept
{
  try { return f(); }
  catch(const std::exception& e) { lastError=e.what(); }
  catch(...) { lastError="Native bridge failed"; }
  return -1;
}
}

#ifdef _WIN32
#define API extern "C" __declspec(dllexport)
#else
#define API extern "C" __attribute__((visibility("default")))
#endif
API const char* mg_error() { return lastError.c_str(); }
API Viewport* mg_create(int w,int h)
{
  Viewport* result=nullptr;
  checked([&]{
    if(w<16 || h<16 || w>4096 || h>4096) throw std::runtime_error("Invalid size");
    result=new Viewport(w,h);
    return 0;
  });
  return result;
}
API void mg_destroy(Viewport* v) { delete v; }
API int mg_begin(Viewport* v)
{
  return checked([&]{
    v->staging={};
    v->staging.scene=std::make_unique<RenderScene>();
    return 0;
  });
}
API int mg_node(Viewport* v,int i,const float* p)
{
  return checked([&]{
    auto n=pose(i,p);
    if(auto* input=v->staging.scene.get())
    {
      auto& model=input->model;
      if(i!=int(model.nodes.size())) throw std::runtime_error("Unexpected node index");
      auto& node=model.nodes.emplace_back();
      node.documentNodeIndex=i;
      node.translation=*n.translation;
      node.rotation=*n.rotation;
      node.scale=*n.scale;
      node.worldTransform=node.localTransform=glm::translate(glm::mat4(1),node.translation)
          * glm::mat4_cast(node.rotation) * glm::scale(glm::mat4(1),node.scale);
      node.firstMeshIndex=uint32_t(model.meshes.size());
      model.rootNodes.push_back(i);
    }
    else v->staging.nodes[i]=n;
    return 0;
  });
}
API int mg_light(Viewport* v,int i,int kind,const float* p)
{
  return checked([&]{
    demo::SceneLight l;
    l.nodeIndex=i;
    l.type=static_cast<demo::SceneLightType>(kind);
    l.color=glm::make_vec3(p);
    l.intensity=p[3];
    l.innerConeAngle=p[4];
    l.outerConeAngle=p[5];
    if(auto* input=v->staging.scene.get())
    {
      l.sourceLightIndex=uint32_t(input->model.lights.size());
      input->model.lights.push_back(l);
    }
    else v->staging.lights[i]=l;
    return 0;
  });
}
API int mg_material(Viewport* v,int i,const float* p,const char* path)
{
  return checked([&]{
    demo::RuntimeMaterialUpdate update{uint32_t(i), glm::make_vec4(p),p[4],p[5],glm::make_vec3(p+6)};
    if(auto* input=v->staging.scene.get())
    {
      if(i!=int(input->model.materials.size())) throw std::runtime_error("Unexpected material index");
      auto& m=input->model.materials.emplace_back();
      m.baseColorFactor=update.baseColor;
      m.metallicFactor=update.metallic;
      m.roughnessFactor=update.roughness;
      m.emissiveFactor=*update.emissive;
      if(path && *path)
      {
        auto found=std::find(input->paths.begin(),input->paths.end(),path);
        m.baseColorTexture=int(found-input->paths.begin());
        if(found==input->paths.end())
        {
          input->paths.emplace_back(path);
          auto& image=input->model.images.emplace_back();
          image.isSrgb=true;
          image.documentImageIndex=m.baseColorTexture;
          image.uri=path;
        }
      }
    }
    else v->staging.materials[i]=update;
    return 0;
  });
}
API int mg_packed(Viewport* v,int material,const uint8_t* bytes,int size)
{
  return checked([&]{
    if(!v->staging.scene || !bytes || size<=0) throw std::runtime_error("Invalid packed image");
    auto& input=*v->staging.scene;
    int id=input.model.materials.at(material).baseColorTexture;
    if(id<0) throw std::runtime_error("Material has no texture");
    input.packed.try_emplace(id,bytes,bytes+size);
    return 0;
  });
}
API int mg_mesh(Viewport* v,int i,int material,int count,const float* positions,const float* normals,
                const float* uv,int indices,const uint32_t* triangles)
{
  return checked([&]{
    if(!v->staging.scene || count<=0 || indices<=0 || indices%3)
      throw std::runtime_error("Invalid mesh batch");
    auto& model=v->staging.scene->model;
    auto& node=model.nodes.at(i);
    auto& m=model.meshes.emplace_back();
    m.documentNodeIndex=m.documentMeshIndex=i;
    m.documentPrimitiveIndex=int(node.meshCount++);
    m.transform=node.worldTransform;
    m.materialIndex=material;
    m.positions.assign(positions,positions+size_t(count)*3);
    m.normals.assign(normals,normals+size_t(count)*3);
    m.texCoords.assign(uv,uv+size_t(count)*2);
    m.indices.assign(triangles,triangles+indices);
    if(*std::max_element(m.indices.begin(),m.indices.end())>=uint32_t(count))
      throw std::runtime_error("Triangle index out of bounds");
    return 0;
  });
}
API int mg_deform(Viewport* v,int node,int count,const float* positions,const float* normals)
{
  return checked([&]{
    if(node<0 || count<=0 || !positions || !normals)throw std::runtime_error("Invalid deformation");
    auto& mesh=v->staging.deformations[node];
    mesh.positions.assign(positions,positions+size_t(count)*3);
    mesh.normals.assign(normals,normals+size_t(count)*3);
    return 0;
  });
}
API int mg_submit(Viewport* v,int rev,const float* camera)
{
  return checked([&]{
    v->staging.view=glm::make_mat4(camera) * glm::mat4(glm::transpose(blenderToRender));
    v->staging.projection=glm::make_mat4(camera+16);
    v->staging.time=camera[32];
    v->staging.interactiveViewport=true;
    v->staging.revision=rev;
    v->submit();
    return 0;
  });
}
API int mg_poll(Viewport* v,int after,uint8_t* dest,size_t bytes)
{
  return checked([&]{
    return v->poll(after,{dest,bytes});
  });
}
API const char* mg_schema()
{
  const char* text=nullptr;
  checked([&]{ text=schema().c_str(); return 0; });
  return text;
}
API int mg_settings(Viewport* v,const float* values,int count)
{
  return checked([&]{
    if(!values || count!=int(catalog().size())) throw std::invalid_argument("Settings schema mismatch");
    RenderSettings settings;
    for(const auto& param:catalog()) settings.set(param,values[size_t(param.id)]);
    settings.validate();
    v->staging.settings=settings;
    return 0;
  });
}
API const char* mg_statistics(Viewport* v)
{
  thread_local std::string result;
  return checked([&]{result=v->statistics();return 0;})<0 ? nullptr : result.c_str();
}

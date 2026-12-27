#include "../../src/loader/Ktx2Loader.h"
#include "../../src/scene/SceneAssetBuilder.h"
#include "../../src/app/BistroGrass.h"
#include "../../src/render/gpu_scene/SceneCandidate.h"
#include "../../src/render/resources/GrassDensity.h"
#include "../../src/scene/geometry/MobileMeshPartition.h"
#include <array>
#include <cstdio>
#include <cstring>

// Optionally exercise the packaged scene, including the actual glTF loader,
// mobile spatial partition, mesh optimization and KTX2 upload payloads.
static int checkScene(const char* path)
{
    demo::GltfModel model;
    demo::GltfLoader loader;
    if (!loader.load(path, model))
    {
        std::fprintf(stderr, "%s\n", loader.getLastError().c_str());
        return 10;
    }
    const auto original = model.materials;
    const auto initialMeshes = model.meshes.size();
    const auto initialImages = model.images.size();
    demo::grass::Field field;
    const auto softCount = demo::grass::plant(model, std::filesystem::path(path).parent_path(), &field);
    if (!softCount || initialMeshes != model.meshes.size() || model.images.size() != initialImages + 1 ||
        original.size() != model.materials.size()) return 20;
    size_t seedCount = 0;
    for (const auto& patch : field)
    {
        for (const auto& seed : patch.seeds)
        {
            if (glm::distance(glm::vec3(seed), glm::vec3(patch.sphere)) > patch.sphere.w+.0001f ||
                seed.w <= 0.f || seed.w >= .5f) return 21;
        }
        seedCount += patch.seeds.size();
    }
    if (seedCount != softCount) return 22;
    model.images.resize(initialImages);
    model.materials = original;
    const auto tufts = demo::grass::plant(model, std::filesystem::path(path).parent_path());
    if (softCount != tufts) return 23;
    size_t beds = 0;
    for (size_t i = 0; i < original.size(); ++i)
    {
        const auto& mat = model.materials[i];
        if (mat.baseColorTexture != original[i].baseColorTexture) return 15;
        if (mat.materialWorkflow == shaderio::LGrassBedWorkflow)
        {
            if (mat.normalTexture != int(model.images.size()-2)) return 16;
            ++beds;
        }
    }
    if (beds != 8) return 17;
    for (auto& mesh : model.meshes)
    {
        if (mesh.materialIndex < 0 || model.materials.at(mesh.materialIndex).name != demo::grass::tuftMaterial)
            continue;
        if (mesh.indices.size() != mesh.positions.size()) return 11;
    }
    demo::partitionMobileMeshes(model, -1);
    const auto runtime = demo::prepareRuntimeScene(demo::SceneAssetBuilder::build(model, {.buildMeshLod = true}));
    const auto& asset = runtime.asset;
    size_t patches = 0, roots = 0, tips = 0;
    for (const auto& mesh : asset.meshes)
    {
        const auto& mat = asset.materials.at(mesh.materialIndex);
        if (mat.name != demo::grass::tuftMaterial) continue;
        if (mesh.alphaMode != 1 || mat.baseColorTexture < 0 || mesh.indexCount >= 4096*3) return 12;
        ++patches;
        for (size_t i = 0; i < mesh.vertexCount; ++i)
        {
            float w;
            std::memcpy(&w, asset.vertexPayload.data()+mesh.vertexOffset+i*48+44, sizeof(w));
            roots += w == 2.f;
            tips += w > 2.f && w < 3.f;
        }
    }
    size_t textures = 0;
    for (const auto& texture : asset.textures)
    {
        if (texture.uri != "grass-bed.ktx2" && texture.uri != "grass-tuft.ktx2") continue;
        demo::Ktx2Loader ktx;
        demo::Ktx2Loader::Ktx2Texture data;
        if (!texture.isKtx2 || !ktx.loadFromMemory(asset.texturePayload.data()+texture.payloadOffset,
            texture.payloadSize, data) || data.format != demo::rhi::TextureFormat::rgba8Srgb ||
            data.width != 512 || data.height != 512 || data.mipLevels != 10) return 13;
        ++textures;
    }
    size_t draws = 0;
    for (const auto& draw : runtime.plan.drawCommands)
    {
        if (asset.materials.at(draw.materialIndex).name != demo::grass::tuftMaterial) continue;
        if (draw.bucket != demo::SceneDrawBucket::AlphaMask) return 18;
        ++draws;
    }
    if (draws != patches) return 19;
    std::printf("%u tufts, %zu patches, %zu roots, %zu tips, %zu textures\n",
                tufts, patches, roots, tips, textures);
    return tufts && roots == 2*tufts && tips == roots && textures == 2 ? 0 : 14;
}

int main(int argc, char** argv)
{
    using namespace demo::grass;
    if (tier(0.f) != 0 || tier(6.99f*6.99f) != 0 || tier(7.f*7.f) != 1 ||
        tier(12.99f*12.99f) != 1 || tier(13.f*13.f) != 2 || tier(20.f*20.f) != 2 ||
        tier(54.f*54.f) != 2 || tier(59.f*59.f) != 2 || distances.w != 54.f) return 24;
    // A patch center can be outside the frustum while the blades on its
    // far edge still project into view. Exercise both sides with w = z.
    glm::mat4 vp(1.f);
    vp[2].w = 1.f;
    vp[3].w = 0.f;
    const ClipGuard guard(vp);
    for (float side : {-1.f,1.f})
    {
        const auto center = vp*glm::vec4(side*3.4f,0.f,1.f,1.f);
        const auto edge = vp*glm::vec4(side*2.7f,0.f,1.7f,1.f);
        if (!guard.outside(center) || guard.outside(center,1.f) || guard.outside(edge)) return 27;
        if (!guard.outside(vp*glm::vec4(0.f,side*4.f,1.f,1.f),1.f)) return 28;
    }
    // Partial workgroups must not index an extra seed, including when one
    // or both of the earlier tiers have been culled entirely.
    for (uint32_t close : {0u,1u,17u})
    for (uint32_t mid : {0u,1u,5u})
    for (uint32_t distant : {0u,1u,10u,11u,19u,32u,20049u})
    {
        const auto work = workLayout(close,mid,distant);
        if (work.z != 64*close+16*mid+6*distant) return 25;
        std::vector<uint64_t> masks(close+mid+distant);
        for (uint32_t i=0;i<work.z;++i)
        {
            const auto blade = decodeGrassLane(i,work.x,work.y,work.w);
            if (blade.index >= 64) return 29;
            auto& mask = masks.at(blade.cell);
            const auto bit = uint64_t{1} << blade.index;
            const auto expected = (0x900fu & bit) ? 2u : (0xffffu & bit) ? 1u : 0u;
            if (grassBladeTier(blade.index) != expected) return 31;
            if (mask & bit) return 30;
            mask |= bit;
        }
        for (size_t i=0;i<masks.size();++i)
            if (masks[i] != (i<close ? UINT64_MAX : i<close+mid ? 0xffffu : 0x900fu)) return 26;
    }
    demo::GltfMeshData mesh;
    demo::grass::append(mesh, {2,1,3, .125f,0,.25f,15});
    const auto& w = mesh.tangents;
    if (w[3] != 2 || w[7] != 2 || w[11] != 2.25f || w[15] != 2.25f) return 1;
    if (mesh.positions[0] != 1.875f || mesh.positions[3] != 2.125f ||
        mesh.positions[6] != mesh.positions[0] || mesh.texCoords[0] < .75f) return 4;
    for (int i = 0; i < 6; ++i)
        if (mesh.indices[i] != mesh.indices[6+(i/3)*3+2-i%3]) return 5;
    try { demo::grass::append(mesh, {0,0,0,0,0,.2f,1}); return 2; }
    catch (const std::runtime_error&) {}
    try { demo::grass::append(mesh, {0,0,0,.2f,0,.2f,16}); return 3; }
    catch (const std::runtime_error&) {}
    return argc > 1 ? checkScene(argv[1]) : 0;
}

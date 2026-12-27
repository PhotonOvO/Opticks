#pragma once

#include "../loader/GltfLoader.h"
#include "../render/resources/ShaderInterop.h"
#include "../scene/geometry/GrassPatch.h"
#include <array>
#include <cmath>
#include <fstream>
#include <stdexcept>

namespace demo::grass {
// GRP1, little-endian. Only one record per clump is stored on disk. Expand
// once before upload, sharing the existing mobile MDI mesh and texture pools.
struct Tuft {
    float x, y, z, dx, dz, height;
    uint32_t cell;
};
static_assert(sizeof(Tuft) == 28);

inline void validate(const Tuft& t)
{
    const float half = std::hypot(t.dx, t.dz);
    if (!(half > 0 && half < .5f && t.height > 0 && t.height < .5f && t.cell < 16) ||
        !std::isfinite(t.x) || !std::isfinite(t.y) || !std::isfinite(t.z))
        throw std::runtime_error("Invalid grass tuft");
}

inline void append(GltfMeshData& mesh, const Tuft& t)
{
    validate(t);
    const float half = std::hypot(t.dx, t.dz);
    const uint32_t first = uint32_t(mesh.positions.size()/3);
    const float u = float(t.cell % 4), v = float(t.cell / 4);
    const float tx = t.dx/half, tz = t.dz/half;
    for (int i = 0; i < 4; ++i)
    {
        const float side = i & 1 ? 1.f : -1.f;
        const float rise = i >= 2 ? t.height : 0.f;
        mesh.positions.insert(mesh.positions.end(), {t.x + side*t.dx, t.y - .006f + rise, t.z + side*t.dz});
        mesh.texCoords.insert(mesh.texCoords.end(), {(u + (i & 1 ? .99f : .01f))*.25f,
                                                     (v + (i >= 2 ? .01f : .987f))*.25f});
        mesh.normals.insert(mesh.normals.end(), {-.18f*tz, .9836666f, .18f*tx});
        // No tuft normal map, so the free tangent sign carries the vertex rise.
        mesh.tangents.insert(mesh.tangents.end(), {tx, 0.f, tz, 2.f + rise});
    }
    // Both windings share vertices. The mobile masked pipeline culls back faces.
    for (auto i : {0u,1u,2u, 2u,1u,3u, 2u,1u,0u, 3u,1u,2u})
        mesh.indices.push_back(first+i);
}

inline int addTexture(GltfModel& model, const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto length = file.tellg();
    if (length < 80 || length > 4*1024*1024) throw std::runtime_error("Invalid grass texture");
    GltfImageData image;
    image.uri = path.filename().string();
    image.mimeType = "image/ktx2";
    image.width = image.height = 512;
    image.channels = 4;
    image.isKtx2 = image.isSrgb = true;
    image.ktx2Data.resize(size_t(length));
    if (!file.seekg(0).read(reinterpret_cast<char*>(image.ktx2Data.data()), length))
        throw std::runtime_error("Truncated grass texture");
    model.images.push_back(std::move(image));
    return int(model.images.size()-1);
}

inline uint32_t plant(GltfModel& model, const std::filesystem::path& folder, Field* software = nullptr)
{
    std::ifstream file(folder / "grass-patches.bin", std::ios::binary);
    auto read = [&](auto& value) {
        if (!file.read(reinterpret_cast<char*>(&value), sizeof(value)))
            throw std::runtime_error("Truncated grass patch data");
    };
    std::array<uint32_t, 4> header{};
    read(header);
    const auto [magic, materials, patches, count] = header;
    if (magic != 0x31505247 || !materials || materials > model.materials.size() ||
        !patches || patches > 4096 || count < patches || count > 500000)
        throw std::runtime_error("Invalid GRP1 header");
    const int turf = addTexture(model, folder / "grass-bed.ktx2");
    for (uint32_t i = 0; i < materials; ++i)
    {
        uint32_t index{};
        read(index);
        auto& mat = model.materials.at(index);
        if (mat.alphaMode != 0 || mat.baseColorTexture < 0 ||
            (mat.name.find("Cobble") == std::string::npos && mat.name.find("Pavement_Brick") == std::string::npos))
            throw std::runtime_error("Grass patch does not match the loaded paving");
        mat.normalTexture = turf;
        mat.metallicRoughnessTexture = -1;
        mat.materialWorkflow = shaderio::LGrassBedWorkflow;
        mat.metallicFactor = 0;
        mat.roughnessFactor = .91f;
    }
    if (software)
    {
        software->clear();
        software->reserve(patches);
    }
    else
    {
        GltfMaterialData tuft;
        tuft.name = tuftMaterial;
        tuft.baseColorTexture = addTexture(model, folder / "grass-tuft.ktx2");
        tuft.metallicFactor = 0;
        tuft.roughnessFactor = .93f;
        tuft.alphaMode = 1;
        tuft.alphaCutoff = .35f;
        model.materials.push_back(std::move(tuft));
    }
    uint32_t remaining = count;
    for (uint32_t i = 0; i < patches; ++i)
    {
        uint32_t size{};
        read(size);
        if (!size || size > 512 || size > remaining) throw std::runtime_error("Invalid grass patch size");
        remaining -= size;
        if (software)
        {
            auto& patch = software->emplace_back();
            patch.seeds.reserve(size);
            glm::vec3 lo(1.e20f), hi(-1.e20f);
            for (uint32_t j = 0; j < size; ++j)
            {
                Tuft t{};
                read(t);
                validate(t);
                const glm::vec3 p(t.x,t.y,t.z);
                patch.seeds.emplace_back(p, t.height);
                lo = glm::min(lo,p);
                hi = glm::max(hi,p);
            }
            patch.sphere = glm::vec4((lo+hi)*.5f, glm::length(hi-lo)*.5f);
            continue;
        }
        GltfMeshData mesh;
        mesh.materialIndex = int(model.materials.size()-1);
        mesh.positions.reserve(size*12);
        mesh.normals.reserve(size*12);
        mesh.tangents.reserve(size*16);
        mesh.texCoords.reserve(size*8);
        mesh.indices.reserve(size*12);
        for (uint32_t j = 0; j < size; ++j)
        {
            Tuft t{};
            read(t);
            append(mesh, t);
        }
        GltfNodeData node;
        node.name = "Grass_" + std::to_string(i);
        node.firstMeshIndex = uint32_t(model.meshes.size());
        node.meshCount = 1;
        model.rootNodes.push_back(int(model.nodes.size()));
        model.nodes.push_back(std::move(node));
        model.meshes.push_back(std::move(mesh));
    }
    if (remaining || file.peek() != std::char_traits<char>::eof())
        throw std::runtime_error("Grass patch count mismatch");
    return count;
}
} // namespace demo::grass

#include "../../src/scene/geometry/MobileMeshPartition.h"
#include <set>

int main()
{
    demo::GltfModel model;
    model.materials.resize(2);
    model.materials[1].alphaMode = 2;
    demo::GltfMeshData mesh;
    mesh.materialIndex = 0;
    mesh.documentMeshIndex = 10;
    for (int i = 0; i < 16; ++i)
    {
        const float x = float((i * 5) % 16);
        for (int corner = 0; corner < 3; ++corner)
        {
            mesh.positions.insert(mesh.positions.end(), {x, float(corner==1), float(corner==2)});
            mesh.texCoords.insert(mesh.texCoords.end(), {x, float(corner)});
            mesh.indices.push_back(uint32_t(mesh.indices.size()));
        }
    }
    model.meshes.assign(3, mesh);
    model.meshes[1].materialIndex = 1;
    model.meshes[2].documentMeshIndex = 20;
    model.nodes.resize(3);
    model.nodes[0].meshCount = 2;
    model.nodes[1].firstMeshIndex = 2;
    model.nodes[1].meshCount = 1;
    model.nodes[2].firstMeshIndex = 3;
    demo::partitionMobileMeshes(model, 20, 4);
    if (model.meshes.size() != 6 || model.nodes[0].meshCount != 5 ||
        model.nodes[1].firstMeshIndex != 5 || model.nodes[1].meshCount != 1 ||
        model.nodes[2].firstMeshIndex != 6 || model.nodes[2].meshCount != 0) return 1;
    if (model.meshes[4].indices != mesh.indices || model.meshes[5].indices != mesh.indices) return 2;
    std::set<float> ids;
    for (int i=0; i<4; ++i)
    {
        const auto& part = model.meshes[i];
        if (part.indices.size()!=12 || part.documentMeshIndex!=10) return 3;
        for (size_t j=0; j<part.indices.size(); ++j)
        {
            const auto k = part.indices[j];
            if (part.positions.at(k*3) != part.texCoords.at(k*2) || part.texCoords.at(k*2+1) != j%3) return 4;
            ids.insert(part.positions.at(k*3));
        }
    }
    return ids.size() == 16 ? 0 : 5;
}

#pragma once

#include <glm/glm.hpp>
#include "../../loader/GltfLoader.h"

#include <cstdint>
#include <vector>

namespace demo
{
	// CPU cache record. GPU import verifies its packed layout.
    struct SceneMeshlet
    {
        glm::vec4 boundsSphere, coneAxisCutoff;
        uint32_t vertexOffset, indexOffset, indexCount, materialIndex;
        uint32_t objectIndex, flags, localIndex, padding;
    };
    static_assert(sizeof(SceneMeshlet) == 64);

    struct MeshletConversionResult
	{
		std::vector<SceneMeshlet> meshlets;
		std::vector<uint32_t> packedIndices;
		uint32_t triangleCount{0};
	};

	class MeshletConverter
	{
	public:
		static MeshletConversionResult convert(const GltfMeshData& mesh, uint32_t maxVertices = 64,
		                                       uint32_t maxTriangles = 124);
	};
} // namespace demo

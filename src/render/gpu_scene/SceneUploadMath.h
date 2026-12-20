#pragma once
#include "MeshRecord.h"
#include <algorithm>

namespace demo
{
	inline glm::vec3 safeNormalize(const glm::vec3& value, const glm::vec3& fallback)
		{
			const float length = glm::length(value);
			return length > 1.0e-5f ? value / length : fallback;
		}

	inline glm::vec4 transformBoundsSphere(const glm::mat4& transform, const glm::vec4& localSphere)
		{
			const glm::vec3 worldCenter = glm::vec3(transform * glm::vec4(glm::vec3(localSphere), 1.0f));
			const float scaleX = glm::length(glm::vec3(transform[0]));
			const float scaleY = glm::length(glm::vec3(transform[1]));
			const float scaleZ = glm::length(glm::vec3(transform[2]));
			const float maxScale = std::max(scaleX, std::max(scaleY, scaleZ));
			return glm::vec4(worldCenter, std::max(localSphere.w * maxScale, 0.0f));
		}



	inline constexpr uint32_t kMaxReasonableObjectCount = 1u << 20;

	[[nodiscard]] inline uint32_t textureUploadMipExtent(uint32_t extent, uint32_t mip) noexcept
	{
		return mip >= 32u ? 1u : std::max(extent >> mip, 1u);
	}

	inline glm::vec4 computeTransformedBoundsSphere(const MeshRecord& meshRecord, const glm::mat4& transform)
	{
		const glm::vec3 localMin = meshRecord.localBoundsMin;
		const glm::vec3 localMax = meshRecord.localBoundsMax;
		const glm::vec3 corners[8] = {
			{localMin.x, localMin.y, localMin.z},
			{localMax.x, localMin.y, localMin.z},
			{localMin.x, localMax.y, localMin.z},
			{localMax.x, localMax.y, localMin.z},
			{localMin.x, localMin.y, localMax.z},
			{localMax.x, localMin.y, localMax.z},
			{localMin.x, localMax.y, localMax.z},
			{localMax.x, localMax.y, localMax.z},
		};

		glm::vec3 worldMin = glm::vec3(transform * glm::vec4(corners[0], 1.0f));
		glm::vec3 worldMax = worldMin;
		for (uint32_t i = 1; i < 8; ++i)
		{
			const glm::vec3 worldCorner = glm::vec3(transform * glm::vec4(corners[i], 1.0f));
			worldMin = glm::min(worldMin, worldCorner);
			worldMax = glm::max(worldMax, worldCorner);
		}

		const glm::vec3 center = (worldMin + worldMax) * 0.5f;
		const float radius = glm::length(worldMax - center);
		return glm::vec4(center, radius);
	}
}

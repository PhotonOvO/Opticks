#pragma once

#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <span>
#include <glm/glm.hpp>

namespace demo
{
	// Called only on a near-map miss. A track is a placement hint. The actual
	// receiver corners, including interpolated poses, still decide cache reuse.
	[[nodiscard]] inline std::optional<glm::vec2> fitShadowTrack(
		std::span<const glm::mat4> cameraToWorld,
		const std::array<glm::vec3, 8>& viewCorners,
		const glm::mat4& lightRotation, float inner, float texel)
	{
		if (cameraToWorld.empty() || !(texel > 0.f && inner > 0.f))
			return std::nullopt;

		glm::vec2 lo(std::numeric_limits<float>::max());
		glm::vec2 hi(std::numeric_limits<float>::lowest());
		for (const auto& pose : cameraToWorld)
		{
			const auto toLight = lightRotation * pose;
			for (const auto& corner : viewCorners)
			{
				const glm::vec2 xy(toLight * glm::vec4(corner, 1.f));
				if (!std::isfinite(xy.x) || !std::isfinite(xy.y))
					return std::nullopt;
				lo = glm::min(lo, xy);
				hi = glm::max(hi, xy);
			}
			if (glm::any(glm::greaterThan(hi - lo, glm::vec2(2.f * inner))))
				return std::nullopt;
		}
		const glm::vec2 center = glm::round((lo + hi) * (0.5f / texel)) * texel;
		if (!glm::all(glm::greaterThanEqual(center, hi - inner)) ||
		    !glm::all(glm::lessThanEqual(center, lo + inner)))
			return std::nullopt;
		return center;
	}
}

#include "../../frame/FrameSubmission.h"
#include "../../gpu_scene/SceneAssetResources.h"
#include <utility>

#include <cstdlib>
#include "../../../rhi/RHIFactory.h"
#include "../../view/ClipSpaceConvention.h"
#include "../../resources/BatchUploadContext.h"
#include "../../../core/ProfilerMarkers.h"
// PNG writer for --dump-frame. tinygltf already compiles STB_IMAGE_WRITE_IMPLEMENTATION into
// its translation unit, so only the declarations are included here; defining the implementation
// again would collide at link time (LNK2005 on stbi_write_*).
#include "stb_image_write.h"


#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <limits>
#include <numeric>
#include <random>
#include <type_traits>
#include <unordered_map>

#include "../../frame/FrameBufferWrites.h"
namespace demo
{
using namespace frame_detail;
		constexpr uint32_t kTestPointLightCount = 128;
	void LightUniforms::updateLightingUniformBuffer(const FrameContext& frame,
	                                               const shaderio::LightingUniforms& lightingUniforms)
	{
		if (frame.frameIndex >= m_frames.m_perFrame.frameUserData.size())
		{
			return;
		}

		PerFrameResources::FrameUserData& frameUserData = m_frames.m_perFrame.frameUserData[frame.frameIndex];
		writeHostVisibleBuffer(m_runtime.device(), frameUserData.lightingBuffer, &lightingUniforms,
		                       sizeof(lightingUniforms));
	}

	void LightUniforms::updateLightCullingUniformBuffer(const FrameContext& frame,
	                                                   const shaderio::LightCullingUniforms& cullingUniforms)
	{
		if (frame.frameIndex >= m_frames.m_perFrame.frameUserData.size())
		{
			return;
		}

		PerFrameResources::FrameUserData& frameUserData = m_frames.m_perFrame.frameUserData[frame.frameIndex];
		writeHostVisibleBuffer(m_runtime.device(), frameUserData.lightCullingBuffer, &cullingUniforms,
		                       sizeof(cullingUniforms));
	}

	void LightUniforms::createSceneLightBuffers()
	{
		if (m_peerAssets.m_resourceBinding.light == nullptr)
		{
			return;
		}
		const uint32_t frameCount = std::max<uint32_t>(1U, static_cast<uint32_t>(m_frames.m_perFrame.frameUserData.size()));
		m_peerAssets.m_resourceBinding.light->init(m_runtime.device(),
		                              LightCreateParams{
			                              .maxPointLights = 256u,
			                              .maxSpotLights = 128u,
			                              .frameCount = frameCount,
		                              });
	}

	void LightUniforms::destroySceneLightBuffers()
	{
		if (m_peerAssets.m_resourceBinding.light != nullptr)
		{
			m_peerAssets.m_resourceBinding.light->deinit();
		}
	}


	void RasterTypes::DebugDrawList::addLine(const glm::vec3& a, const glm::vec3& b, const glm::vec4& color)
	{
		vertices.push_back(shaderio::DebugLineVertex{a, color});
		vertices.push_back(shaderio::DebugLineVertex{b, color});
	}

	void RasterTypes::DebugDrawList::addAabb(const Aabb& bounds, const glm::vec4& color)
	{
		if (!bounds.valid)
		{
			return;
		}

		const std::array<glm::vec3, 8> corners{
			{
				{bounds.min.x, bounds.min.y, bounds.min.z},
				{bounds.max.x, bounds.min.y, bounds.min.z},
				{bounds.min.x, bounds.max.y, bounds.min.z},
				{bounds.max.x, bounds.max.y, bounds.min.z},
				{bounds.min.x, bounds.min.y, bounds.max.z},
				{bounds.max.x, bounds.min.y, bounds.max.z},
				{bounds.min.x, bounds.max.y, bounds.max.z},
				{bounds.max.x, bounds.max.y, bounds.max.z},
			}
		};
		addFrustum(corners, color);
	}

	void RasterTypes::DebugDrawList::addFrustum(const std::array<glm::vec3, 8>& corners, const glm::vec4& color)
	{
		static constexpr std::array<std::pair<uint32_t, uint32_t>, 12> kEdges{
			{
				{0, 1}, {1, 3}, {3, 2}, {2, 0},
				{4, 5}, {5, 7}, {7, 6}, {6, 4},
				{0, 4}, {1, 5}, {2, 6}, {3, 7},
			}
		};

		for (const auto& [a, b] : kEdges)
		{
			addLine(corners[a], corners[b], color);
		}
	}

	void RasterTypes::DebugDrawList::addSphere(const glm::vec3& center, float radius, const glm::vec4& color,
	                                            uint32_t segments)
	{
		if (radius <= 0.0f || segments < 3)
		{
			return;
		}

		const float delta = 6.28318530718f / static_cast<float>(segments);
		for (uint32_t i = 0; i < segments; ++i)
		{
			const float angle0 = delta * static_cast<float>(i);
			const float angle1 = delta * static_cast<float>(i + 1);
			addLine(center + glm::vec3(std::cos(angle0) * radius, 0.0f, std::sin(angle0) * radius),
			        center + glm::vec3(std::cos(angle1) * radius, 0.0f, std::sin(angle1) * radius), color);
			addLine(center + glm::vec3(0.0f, std::cos(angle0) * radius, std::sin(angle0) * radius),
			        center + glm::vec3(0.0f, std::cos(angle1) * radius, std::sin(angle1) * radius), color);
			addLine(center + glm::vec3(std::cos(angle0) * radius, std::sin(angle0) * radius, 0.0f),
			        center + glm::vec3(std::cos(angle1) * radius, std::sin(angle1) * radius, 0.0f), color);
		}
	}

	void RasterTypes::DebugDrawList::addArrow(const glm::vec3& origin, const glm::vec3& direction, float length,
	                                           const glm::vec4& color)
	{
		if (length <= 0.0f)
		{
			return;
		}

		const glm::vec3 dir = glm::normalize(direction);
		const glm::vec3 end = origin + dir * length;
		addLine(origin, end, color);

		const glm::vec3 reference = std::abs(dir.y) > 0.95f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
		const glm::vec3 tangent = glm::normalize(glm::cross(dir, reference));
		const glm::vec3 bitangent = glm::normalize(glm::cross(dir, tangent));
		const float headLength = length * 0.15f;
		addLine(end, end - dir * headLength + tangent * headLength * 0.5f, color);
		addLine(end, end - dir * headLength - tangent * headLength * 0.5f, color);
		addLine(end, end - dir * headLength + bitangent * headLength * 0.5f, color);
		addLine(end, end - dir * headLength - bitangent * headLength * 0.5f, color);
	}

	RasterTypes::Aabb LightUniforms::computeSceneBounds(const GltfUploadResult* gltfModel,
	                                                    const RenderSceneView* renderSceneView) const
	{
		Aabb bounds{};

		if (renderSceneView != nullptr && renderSceneView->sceneBoundsValid)
		{
			bounds.min = renderSceneView->sceneBoundsMin;
			bounds.max = renderSceneView->sceneBoundsMax;
			bounds.valid = true;
			return bounds;
		}

		const MeshHandle* meshHandles = nullptr;
		uint32_t meshCount = 0;
		if (renderSceneView != nullptr && renderSceneView->meshHandles != nullptr && renderSceneView->
			meshHandleCount > 0u)
		{
			meshHandles = renderSceneView->meshHandles;
			meshCount = renderSceneView->meshHandleCount;
		}
		else if (gltfModel != nullptr && !gltfModel->meshes.empty())
		{
			meshHandles = gltfModel->meshes.data();
			meshCount = static_cast<uint32_t>(gltfModel->meshes.size());
		}

		if (meshHandles == nullptr || meshCount == 0u)
		{
			return bounds;
		}

		bounds.min = glm::vec3(std::numeric_limits<float>::max());
		bounds.max = glm::vec3(std::numeric_limits<float>::lowest());
		bounds.valid = false;

		for (uint32_t meshIndex = 0; meshIndex < meshCount; ++meshIndex)
		{
			const MeshHandle meshHandle = meshHandles[meshIndex];
			const MeshRecord* mesh = nullptr;
			if (mesh == nullptr && m_peerAssets.m_resourceBinding.mesh != nullptr)
				mesh = m_peerAssets.m_resourceBinding.mesh->tryGet(meshHandle);
			if (mesh == nullptr)
			{
				continue;
			}

			bounds.min = glm::min(bounds.min, mesh->worldBoundsMin);
			bounds.max = glm::max(bounds.max, mesh->worldBoundsMax);
			bounds.valid = true;
		}

		return bounds;
	}

	// Scripted single-emitter event sequence (docs/rtgi-quality-tasks.md item 1).
	//
	// Legacy analytic-light fixture (not the emissive-mesh scene-transaction fixture added by T009).
	// This local light is deliberately independent of geometry: its per-frame position/intensity live
	// in the light buffer. It must not be reported as moving emissive triangles; T009 separately audits
	// actual scene-instance transforms, the emitter inventory and independent mesh-state references.
	//
	//   MGIP_LIGHT_SCRIPT="aEnd,bEnd[,offIntensity]"  seconds; before aEnd the light sits at A, between
	//                                                aEnd and bEnd at B, afterwards off (intensity 0)
	//   MGIP_LIGHT_STATE=A|B|off                     pins one state (used for the converged references)
	//   MGIP_LIGHT_A=x,y,z / MGIP_LIGHT_B=x,y,z      optional position overrides (defaults inside the
	//                                                emitter room, in front of the automation camera)
	// Emits one log line whenever the active state changes so the report can state the exact render frame.
	bool LightUniforms::applyScriptedLightEvent(const RenderParams& params)
	{
		const char* script = std::getenv("MGIP_LIGHT_SCRIPT");
		const char* pinned = std::getenv("MGIP_LIGHT_STATE");
		if (script == nullptr && pinned == nullptr)
		{
			return false;
		}
		auto parsePos = [](const char* env, const glm::vec3& fallback) {
			const char* v = std::getenv(env);
			if (v == nullptr) return fallback;
			float x = 0.0f, y = 0.0f, z = 0.0f;
			if (std::sscanf(v, "%f,%f,%f", &x, &y, &z) != 3) return fallback;
			return glm::vec3(x, y, z);
		};
		const glm::vec3 pointA = parsePos("MGIP_LIGHT_A", glm::vec3(4.5f, 6.2f, -9.0f));
		const glm::vec3 pointB = parsePos("MGIP_LIGHT_B", glm::vec3(11.5f, 6.2f, -9.0f));
		const float intensity = 40.0f;
		const float range = 7.0f;

		char state = 'A';
		if (pinned != nullptr)
		{
			state = (pinned[0] == 'B' || pinned[0] == 'b') ? 'B'
			      : (pinned[0] == 'o' || pinned[0] == 'O') ? 'O' : 'A';
		}
		else
		{
			float aEnd = 1.0f, bEnd = 2.0f;
			std::sscanf(script, "%f,%f", &aEnd, &bEnd);
			const float t = params.timeSeconds;
			state = (t < aEnd) ? 'A' : (t < bEnd) ? 'B' : 'O';
		}

		m_testPointLights.clear();
		m_testPointLightMotions.clear();
		m_testSpotLights.clear();
		if (state != 'O')
		{
			shaderio::LightData light{};
			light.positionOrDirection = (state == 'A') ? pointA : pointB;
			light.color = glm::vec3(1.0f, 0.97f, 0.92f);
			light.intensity = intensity;
			light.range = range;
			light.lightType = shaderio::LLightTypePoint;
			m_testPointLights.push_back(light);
		}
		if (m_scriptedLightState != state)
		{
			m_scriptedLightState = state;
			LOGI("[LightEvent] frame_time=%.3f state=%c position=(%.2f,%.2f,%.2f) intensity=%.1f lights=%zu",
			     params.timeSeconds, state,
			     state == 'O' ? 0.0f : (state == 'A' ? pointA.x : pointB.x),
			     state == 'O' ? 0.0f : pointA.y,
			     state == 'O' ? 0.0f : (state == 'A' ? pointA.z : pointB.z),
			     state == 'O' ? 0.0f : intensity, m_testPointLights.size());
		}
		return true;
	}

	void LightUniforms::ensureTestPointLights(const RenderParams& params)
	{
		if (applyScriptedLightEvent(params))
		{
			return;
		}
		glm::vec3 minBounds(-12.0f, 0.5f, -12.0f);
		glm::vec3 maxBounds(12.0f, 6.0f, 12.0f);
		if (m_frameLightingState.sceneBounds.valid)
		{
			minBounds = m_frameLightingState.sceneBounds.min;
			maxBounds = m_frameLightingState.sceneBounds.max;
			const glm::vec3 size = glm::max(maxBounds - minBounds, glm::vec3(1.0f));
			minBounds += size * 0.08f;
			maxBounds -= size * 0.08f;
		}

		const glm::vec3 sceneMinBounds = minBounds;
		const glm::vec3 sceneMaxBounds = maxBounds;
		const glm::vec3 sceneBoundsSize = glm::max(sceneMaxBounds - sceneMinBounds, glm::vec3(1.0f));
		const float sceneBoundsEpsilon = std::max(0.1f, glm::length(sceneBoundsSize) * 0.01f);
		const bool sceneBoundsChanged =
			!m_testPointLightSceneBounds.valid ||
			glm::length(m_testPointLightSceneBounds.min - sceneMinBounds) > sceneBoundsEpsilon ||
			glm::length(m_testPointLightSceneBounds.max - sceneMaxBounds) > sceneBoundsEpsilon;

		if (sceneBoundsChanged)
		{
			m_testPointLights.clear();
			m_testPointLightMotions.clear();
			m_testPointLightSceneBounds.min = sceneMinBounds;
			m_testPointLightSceneBounds.max = sceneMaxBounds;
			m_testPointLightSceneBounds.valid = true;
		}

		if (m_frameLightingState.sceneBounds.valid && params.cameraUniforms != nullptr)
		{
			const glm::mat4 inverseView = glm::inverse(params.cameraUniforms->view);
			const glm::vec3 cameraPosition = params.cameraUniforms->cameraPosition;
			const glm::vec3 cameraForward = -glm::normalize(glm::vec3(inverseView[2]));
			const float sceneDiagonal = glm::length(sceneBoundsSize);
			const float focusDistance = glm::clamp(sceneDiagonal * 0.08f, 8.0f, 35.0f);
			const float fieldRadius = glm::clamp(sceneDiagonal * 0.16f, 14.0f, 70.0f);
			const glm::vec3 focus = glm::clamp(cameraPosition + cameraForward * focusDistance, sceneMinBounds,
			                                   sceneMaxBounds);
			const glm::vec3 halfExtent(fieldRadius, std::max(6.0f, fieldRadius * 0.45f), fieldRadius);
			const glm::vec3 localMin = glm::max(sceneMinBounds, focus - halfExtent);
			const glm::vec3 localMax = glm::min(sceneMaxBounds, focus + halfExtent);
			if (glm::all(glm::greaterThan(localMax - localMin, glm::vec3(0.25f))))
			{
				minBounds = localMin;
				maxBounds = localMax;
			}
		}

		std::mt19937 rng(0x5EED1234u);
		std::uniform_real_distribution<float> unit(0.0f, 1.0f);
		std::uniform_real_distribution<float> phaseDistribution(0.0f, 6.28318530718f);
		std::uniform_real_distribution<float> speedDistribution(0.25f, 1.2f);
		std::uniform_real_distribution<float> amplitudeDistribution(0.06f, 0.18f);

		const glm::vec3 boundsSize = glm::max(maxBounds - minBounds, glm::vec3(1.0f));
		if (m_testPointLights.empty())
		{
			m_testPointLights.reserve(kTestPointLightCount);
			m_testPointLightMotions.reserve(kTestPointLightCount);
			for (uint32_t i = 0; i < kTestPointLightCount; ++i)
			{
				TestPointLightMotion motion{};
				motion.baseT = glm::vec3(unit(rng), unit(rng), unit(rng));
				motion.phase = glm::vec3(phaseDistribution(rng), phaseDistribution(rng), phaseDistribution(rng));
				motion.speed = glm::vec3(speedDistribution(rng), speedDistribution(rng), speedDistribution(rng));
				motion.amplitude = boundsSize * glm::vec3(amplitudeDistribution(rng), amplitudeDistribution(rng),
				                                          amplitudeDistribution(rng));
				motion.radiusT = unit(rng);
				motion.intensityT = unit(rng);
				m_testPointLightMotions.push_back(motion);

				shaderio::LightData light{};
				light.positionOrDirection = glm::mix(minBounds, maxBounds, motion.baseT);
				light.color = glm::vec3(0.35f + unit(rng) * 0.65f,
				                        0.35f + unit(rng) * 0.65f,
				                        0.35f + unit(rng) * 0.65f);
				light.spotDirection = glm::vec3(0.0f, -1.0f, 0.0f);
				light.spotInnerAngle = 0.0f;
				light.lightType = shaderio::LLightTypePoint;
				light.spotOuterAngle = 0.0f;
				m_testPointLights.push_back(light);
			}

			m_testSpotLights.clear();
			LOGI("Generated %zu animated random point lights for LightCoarseCulling", m_testPointLights.size());
		}

		const float time = params.debugOptions.freezeTestPointLights ? 0.0f : params.timeSeconds;
		const float maxRadius = std::max(0.1f, params.debugOptions.pointLightMaxRadius);
		const float minRadius = std::min(maxRadius, std::max(0.25f, maxRadius * 0.35f));
		const float intensityScale = std::max(0.0f, params.debugOptions.pointLightIntensityScale);
		for (size_t i = 0; i < m_testPointLights.size() && i < m_testPointLightMotions.size(); ++i)
		{
			const TestPointLightMotion& motion = m_testPointLightMotions[i];
			const glm::vec3 basePosition = glm::mix(minBounds, maxBounds, motion.baseT);
			const glm::vec3 offset(
				std::sin(time * motion.speed.x + motion.phase.x) * motion.amplitude.x,
				std::sin(time * motion.speed.y + motion.phase.y) * motion.amplitude.y,
				std::cos(time * motion.speed.z + motion.phase.z) * motion.amplitude.z);
			m_testPointLights[i].positionOrDirection = glm::clamp(basePosition + offset, minBounds, maxBounds);
			m_testPointLights[i].range = glm::mix(minRadius, maxRadius, motion.radiusT);
			m_testPointLights[i].intensity = glm::mix(8.0f, 26.0f, motion.intensityT) * intensityScale;
		}
	}

	std::array<glm::vec3, 8> LightUniforms::computePerspectiveFrustumCorners(
		const shaderio::CameraUniforms& cameraUniforms,
		float nearDistance,
		float farDistance) const
	{
		const glm::mat4 inverseView = glm::inverse(cameraUniforms.view);
		const glm::vec3 position = cameraUniforms.cameraPosition;
		const glm::vec3 right = glm::normalize(glm::vec3(inverseView[0]));
		const glm::vec3 up = glm::normalize(glm::vec3(inverseView[1]));
		const glm::vec3 forward = -glm::normalize(glm::vec3(inverseView[2]));

		const float tanHalfFovX = 1.0f / std::abs(cameraUniforms.projection[0][0]);
		const float tanHalfFovY = 1.0f / std::abs(cameraUniforms.projection[1][1]);

		const float nearHalfWidth = nearDistance * tanHalfFovX;
		const float nearHalfHeight = nearDistance * tanHalfFovY;
		const float farHalfWidth = farDistance * tanHalfFovX;
		const float farHalfHeight = farDistance * tanHalfFovY;

		const glm::vec3 nearCenter = position + forward * nearDistance;
		const glm::vec3 farCenter = position + forward * farDistance;

		return {
			{
				nearCenter - right * nearHalfWidth - up * nearHalfHeight,
				nearCenter + right * nearHalfWidth - up * nearHalfHeight,
				nearCenter - right * nearHalfWidth + up * nearHalfHeight,
				nearCenter + right * nearHalfWidth + up * nearHalfHeight,
				farCenter - right * farHalfWidth - up * farHalfHeight,
				farCenter + right * farHalfWidth - up * farHalfHeight,
				farCenter - right * farHalfWidth + up * farHalfHeight,
				farCenter + right * farHalfWidth + up * farHalfHeight,
			}
		};
	}

	std::array<glm::vec3, 8> LightUniforms::computeOrthoFrustumCorners(const glm::mat4& inverseViewProjection) const
	{
		const clipspace::ProjectionConvention projectionConvention =
			clipspace::getProjectionConvention(toClipSpaceBackend(m_state.m_backend));
		const std::array<glm::vec3, 8> clipCorners{
			{
				{-1.0f, -1.0f, projectionConvention.ndcNearZ},
				{1.0f, -1.0f, projectionConvention.ndcNearZ},
				{-1.0f, 1.0f, projectionConvention.ndcNearZ},
				{1.0f, 1.0f, projectionConvention.ndcNearZ},
				{-1.0f, -1.0f, projectionConvention.ndcFarZ},
				{1.0f, -1.0f, projectionConvention.ndcFarZ},
				{-1.0f, 1.0f, projectionConvention.ndcFarZ},
				{1.0f, 1.0f, projectionConvention.ndcFarZ},
			}
		};

		std::array<glm::vec3, 8> worldCorners{};
		for (size_t i = 0; i < clipCorners.size(); ++i)
		{
			const glm::vec4 world = inverseViewProjection * glm::vec4(clipCorners[i], 1.0f);
			worldCorners[i] = glm::vec3(world) / world.w;
		}
		return worldCorners;
	}

	shaderio::LightCullingUniforms LightUniforms::buildLightCullingUniforms(const RenderParams& params) const
	{
		shaderio::LightCullingUniforms uniforms{};
		const rhi::Extent2D extent = m_peerTargets.m_swapchainDependent.sceneTargets.displayExtent;

		shaderio::CameraUniforms camera{};
		if (params.cameraUniforms != nullptr)
		{
			camera = *params.cameraUniforms;
		}
		else
		{
			camera.view = glm::lookAt(glm::vec3(8.0f, 2.0f, 0.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
			camera.projection = clipspace::makePerspectiveProjection(
				glm::radians(45.0f), 16.0f / 9.0f, 0.1f, 100.0f,
				clipspace::getProjectionConvention(toClipSpaceBackend(m_state.m_backend)));
			camera.viewProjection = camera.projection * camera.view;
			camera.inverseViewProjection = glm::inverse(camera.viewProjection);
			camera.unjitteredViewProjection = camera.viewProjection;
			camera.unjitteredInverseViewProjection = camera.inverseViewProjection;
			camera.prevUnjitteredViewProjection = camera.viewProjection;
			camera.prevJitteredViewProjection = camera.viewProjection;
			camera.cameraPosition = glm::vec3(8.0f, 2.0f, 0.0f);
		}

		const clipspace::ProjectionConvention projectionConvention =
			clipspace::getProjectionConvention(toClipSpaceBackend(m_state.m_backend));
		const float nearPlane = std::abs(
			clipspace::extractNearPlane(camera.projection, projectionConvention));
		const float farPlane = std::abs(clipspace::extractFarPlane(camera.projection, projectionConvention));

		uniforms.screenSizeAndClipPlanes = glm::vec4(
			static_cast<float>(extent.width),
			static_cast<float>(extent.height),
			nearPlane,
			farPlane);
		uniforms.viewMatrix = camera.view;
		uniforms.projectionMatrix = camera.projection;
		uniforms.invProjectionMatrix = glm::inverse(camera.projection);
		return uniforms;
	}

	RasterTypes::FrameLightingState LightUniforms::buildFrameLightingState(const RenderParams& params, const RenderSceneView* sceneView) const
	{
		FrameLightingState state{};
		const shaderio::CameraUniforms fallbackCamera{
			.view = glm::lookAt(glm::vec3(8.0f, 2.0f, 0.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
			.projection = [this]
			{
				return clipspace::makePerspectiveProjection(
					glm::radians(45.0f), 16.0f / 9.0f, 0.1f, 100.0f,
					clipspace::getProjectionConvention(toClipSpaceBackend(m_state.m_backend)));
			}(),
			.viewProjection = glm::mat4(1.0f),
			.inverseViewProjection = glm::mat4(1.0f),
			.prevView = glm::mat4(1.0f),
			.prevProjection = glm::mat4(1.0f),
			.prevViewProjection = glm::mat4(1.0f),
			.unjitteredViewProjection = glm::mat4(1.0f),
			.unjitteredInverseViewProjection = glm::mat4(1.0f),
			.prevUnjitteredViewProjection = glm::mat4(1.0f),
			.prevJitteredViewProjection = glm::mat4(1.0f),
			.cameraPosition = glm::vec3(8.0f, 2.0f, 0.0f),
			.shadowConstantBias = 0.0f,
			.shadowDirectionAndSlopeBias = glm::vec4(0.0f),
		};

		const shaderio::CameraUniforms* lightCamera =
			params.cullingCameraUniforms != nullptr ? params.cullingCameraUniforms : params.cameraUniforms;
		shaderio::CameraUniforms camera = lightCamera != nullptr ? *lightCamera : fallbackCamera;
		if (lightCamera == nullptr)
		{
			camera.viewProjection = camera.projection * camera.view;
			camera.inverseViewProjection = glm::inverse(camera.viewProjection);
			camera.unjitteredViewProjection = camera.viewProjection;
			camera.unjitteredInverseViewProjection = camera.inverseViewProjection;
			camera.prevUnjitteredViewProjection = camera.viewProjection;
			camera.prevJitteredViewProjection = camera.viewProjection;
			camera.shadowConstantBias = 0.0f;
			camera.shadowDirectionAndSlopeBias = glm::vec4(0.0f);
		}

		state.sceneBounds = computeSceneBounds(params.gltfModel, sceneView);

		const glm::vec3 lightTravelDir = glm::normalize(params.lightSettings.direction);
		const glm::vec3 dirToLight = -lightTravelDir;
		const bool observerFrozen = params.cullingCameraUniforms != nullptr;
		if (params.debugOptions.enabled || observerFrozen)
		{
			// Legacy single-shadow fitting is retained only for debug visualization.
			// Use the stable camera contract so TAA jitter cannot move the overlay.
			const shaderio::CameraUniforms shadowFitCamera =
				makeUnjitteredShadowFitCamera(camera);
			const clipspace::ProjectionConvention projectionConvention =
				clipspace::getProjectionConvention(toClipSpaceBackend(m_state.m_backend));
			const float cameraNear = std::abs(
				clipspace::extractNearPlane(shadowFitCamera.projection, projectionConvention));
			const float cameraFar =
				std::abs(clipspace::extractFarPlane(shadowFitCamera.projection, projectionConvention));
			state.shadowDistance = glm::clamp(params.lightSettings.shadowDistance, cameraNear + 0.5f,
			                                  std::max(cameraFar, cameraNear + 1.0f));
			state.viewFrustumCorners = clipspace::isOrthographicProjection(shadowFitCamera.projection)
				? computeOrthoFrustumCorners(shadowFitCamera.inverseViewProjection)
				: computePerspectiveFrustumCorners(shadowFitCamera, cameraNear, state.shadowDistance);

			std::array<glm::vec3, 8> shadowFitCorners = state.viewFrustumCorners;
			if (state.sceneBounds.valid)
			{
				shadowFitCorners = {
				{
					{state.sceneBounds.min.x, state.sceneBounds.min.y, state.sceneBounds.min.z},
					{state.sceneBounds.max.x, state.sceneBounds.min.y, state.sceneBounds.min.z},
					{state.sceneBounds.min.x, state.sceneBounds.max.y, state.sceneBounds.min.z},
					{state.sceneBounds.max.x, state.sceneBounds.max.y, state.sceneBounds.min.z},
					{state.sceneBounds.min.x, state.sceneBounds.min.y, state.sceneBounds.max.z},
					{state.sceneBounds.max.x, state.sceneBounds.min.y, state.sceneBounds.max.z},
					{state.sceneBounds.min.x, state.sceneBounds.max.y, state.sceneBounds.max.z},
					{state.sceneBounds.max.x, state.sceneBounds.max.y, state.sceneBounds.max.z},
				}
			};
			}

			glm::vec3 center(0.0f);
			for (const glm::vec3& corner : shadowFitCorners)
			{
				center += corner;
			}
			center /= static_cast<float>(shadowFitCorners.size());

			const glm::vec3 upReference =
				std::abs(lightTravelDir.y) > 0.95f ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);

			float radius = 0.0f;
			for (const glm::vec3& corner : shadowFitCorners)
			{
				radius = std::max(radius, glm::length(corner - center));
			}
			radius = std::max(radius, 5.0f);

			state.lightAnchor = center;
			const glm::vec3 lightPosition = center - lightTravelDir * (radius + 10.0f);
			const glm::mat4 lightView = glm::lookAt(lightPosition, center, upReference);

			glm::vec3 minExtents(std::numeric_limits<float>::max());
			glm::vec3 maxExtents(std::numeric_limits<float>::lowest());
			for (const glm::vec3& corner : shadowFitCorners)
			{
				const glm::vec3 lightSpace = glm::vec3(lightView * glm::vec4(corner, 1.0f));
				minExtents = glm::min(minExtents, lightSpace);
				maxExtents = glm::max(maxExtents, lightSpace);
			}

			const float xyExtent = std::max(maxExtents.x - minExtents.x, maxExtents.y - minExtents.y) * 0.5f + 2.0f;
			glm::vec2 lightSpaceCenter((minExtents.x + maxExtents.x) * 0.5f, (minExtents.y + maxExtents.y) * 0.5f);
			const uint32_t shadowMapSize =
				m_peerTargets.m_swapchainDependent.sceneTargets.shadowMapExtent.width > 0u
					? m_peerTargets.m_swapchainDependent.sceneTargets.shadowMapExtent.width
					: SceneTargetView::kDefaultShadowMapSize;
			const float texelWorldSize = (xyExtent * 2.0f) / static_cast<float>(shadowMapSize);
			lightSpaceCenter = glm::floor(lightSpaceCenter / texelWorldSize) * texelWorldSize;

			minExtents.x = lightSpaceCenter.x - xyExtent;
			maxExtents.x = lightSpaceCenter.x + xyExtent;
			minExtents.y = lightSpaceCenter.y - xyExtent;
			maxExtents.y = lightSpaceCenter.y + xyExtent;
			minExtents.z -= radius * 2.0f + 20.0f;
			maxExtents.z += 20.0f;

			const glm::mat4 lightProjection = clipspace::makeOrthographicProjection(
				minExtents.x, maxExtents.x, minExtents.y, maxExtents.y, -maxExtents.z, -minExtents.z,
				projectionConvention);
			state.shadowCamera.view = lightView;
			state.shadowCamera.projection = lightProjection;
			state.shadowCamera.viewProjection = lightProjection * lightView;
			state.shadowCamera.inverseViewProjection = glm::inverse(state.shadowCamera.viewProjection);
			state.shadowCamera.unjitteredViewProjection = state.shadowCamera.viewProjection;
			state.shadowCamera.unjitteredInverseViewProjection = state.shadowCamera.inverseViewProjection;
			state.shadowCamera.prevUnjitteredViewProjection = state.shadowCamera.viewProjection;
			state.shadowCamera.prevJitteredViewProjection = state.shadowCamera.viewProjection;
			state.shadowCamera.cameraPosition = lightPosition;
			// shader.shadow applies only a caster world-normal offset. Receiver depthBias
			// is converted with the selected cascade's invDepthRange in the lighting shader,
			// so forwarding it through the shadow camera would apply it twice in mixed units.
			state.shadowCamera.shadowConstantBias = 0.0f;
			state.shadowCamera.shadowDirectionAndSlopeBias =
				glm::vec4(dirToLight, std::max(params.lightSettings.normalBias, 0.0f));
			state.shadowFrustumCorners = computeOrthoFrustumCorners(glm::inverse(state.shadowCamera.viewProjection));
		}

		// Populate CSM cascade matrices and split distances for LightParams from the
		// renderer-supplied read-only shadow snapshot.
		const shaderio::ShadowUniforms* shadowData = m_shadowLightingSnapshot.shadowUniforms;
		if (shadowData != nullptr)
		{
			for (int i = 0; i < shaderio::LCascadeCount; ++i)
			{
				state.lightParams.worldToShadow[i] = shadowData->cascadeViewProjection[i];
			}
			const shaderio::CascadeShadowParams& sourceCascadeParams = shadowData->cascadeSplitDistances;
			shaderio::CascadeShadowParams& lightingCascadeParams = state.lightParams.cascadeSplitDistances;
			lightingCascadeParams.x = sourceCascadeParams.x;
			lightingCascadeParams.y = sourceCascadeParams.y;
			lightingCascadeParams.z = sourceCascadeParams.z;
			lightingCascadeParams.w = sourceCascadeParams.w;
			lightingCascadeParams.invDepthRange = sourceCascadeParams.invDepthRange;
			lightingCascadeParams.worldTexelSize = sourceCascadeParams.worldTexelSize;
		}
		const uint32_t cascadeResolution = std::max(1u, m_shadowLightingSnapshot.cascadeResolution);
		state.lightParams.lightDirectionAndShadowStrength =
			glm::vec4(dirToLight, params.lightSettings.shadowStrength);
		state.lightParams.lightColorAndNormalBias = glm::vec4(params.lightSettings.color,
		                                                      params.lightSettings.normalBias);
		state.lightParams.ambientColorAndTexelSize =
			glm::vec4(params.lightSettings.ambient,
			          1.0f / static_cast<float>(cascadeResolution));
		state.lightParams.shadowMetrics = glm::vec4(
			1.0f / static_cast<float>(cascadeResolution),
			params.lightSettings.depthBias,
			params.lightSettings.normalBias,
			static_cast<float>(m_shadowLightingSnapshot.cascadeCount));
		const auto& environment = m_peerAssets.m_sceneAssets->environment();
		state.lightParams.iblParams = glm::vec4(
			params.debugOptions.enableIBL ? 1.0f : 0.0f,
			params.debugOptions.iblIntensity,
			static_cast<float>(environment.mipLevels > 0 ? environment.mipLevels - 1u : 0u),
			environment.usable ? 1.0f : 0.0f);
		state.lightParams.iblDebugInfo = glm::vec4(static_cast<float>(params.debugOptions.iblDebugMode), 0.0f, 0.0f,
		                                           0.0f);
		state.lightParams.indirectLightingLifecycleInfo = glm::vec4(0.0f);
		return state;
	}

	void LightUniforms::buildDebugDrawList(const RenderParams& params)
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.BuildDebugDrawList");
		m_debugDrawList.clear();
		if (!params.debugOptions.enabled)
		{
			return;
		}

		if (params.debugOptions.showSceneBounds)
		{
			m_debugDrawList.addAabb(m_frameLightingState.sceneBounds, glm::vec4(0.20f, 0.85f, 0.35f, 0.90f));
		}
		if (params.debugOptions.showShadowFrustum)
		{
			m_debugDrawList.addFrustum(m_frameLightingState.shadowFrustumCorners,
			                           glm::vec4(0.95f, 0.75f, 0.20f, 0.90f));
		}
		if (params.debugOptions.showViewFrustum)
		{
			m_debugDrawList.addFrustum(m_frameLightingState.viewFrustumCorners, glm::vec4(0.25f, 0.65f, 1.00f, 0.85f));
		}
		if (params.debugOptions.showLightDirection)
		{
			m_debugDrawList.addArrow(m_frameLightingState.lightAnchor, glm::normalize(params.lightSettings.direction),
			                         6.0f,
			                         glm::vec4(1.00f, 0.55f, 0.10f, 0.95f));
		}
		if (params.debugOptions.enablePointLights && params.debugOptions.showPointLights)
		{
			float markerRadius = 0.18f;
			if (m_frameLightingState.sceneBounds.valid)
			{
				const glm::vec3 boundsSize = glm::max(
					m_frameLightingState.sceneBounds.max - m_frameLightingState.sceneBounds.min,
					glm::vec3(1.0f));
				markerRadius = glm::clamp(glm::length(boundsSize) * 0.0025f, 0.18f, 1.5f);
			}
			for (const shaderio::LightData& light : m_testPointLights)
			{
				const glm::vec4 color(light.color, 0.85f);
				m_debugDrawList.addSphere(light.positionOrDirection, markerRadius, color, 12);
				m_debugDrawList.addSphere(light.positionOrDirection, light.range, glm::vec4(light.color, 0.22f), 24);
			}
		}
		const shaderio::CameraUniforms* cullDistCamera =
			params.cullingCameraUniforms != nullptr ? params.cullingCameraUniforms : params.cameraUniforms;
		if (params.debugOptions.showCullDistance && cullDistCamera != nullptr)
		{
			m_debugDrawList.addSphere(cullDistCamera->cameraPosition, params.debugOptions.cullDistance,
			                          glm::vec4(0.95f, 0.20f, 0.30f, 0.70f), 48);
		}
	}

	bool LightUniforms::getIBLEnvironmentLoaded() const
	{
		return m_peerAssets.m_sceneAssets->environment().usable;
	}

	bool LightUniforms::getIBLUsingFallback() const
	{
		return !m_peerAssets.m_sceneAssets->environment().usable;
	}

	rhi::TextureFormat LightUniforms::getIBLEnvironmentFormat() const
	{
		return m_peerAssets.m_sceneAssets->environment().format;
	}

	rhi::Extent2D LightUniforms::getIBLEnvironmentExtent() const
	{
		const auto& environment = m_peerAssets.m_sceneAssets->environment();
		return {environment.width, environment.height};
	}

	uint32_t LightUniforms::getIBLEnvironmentMipCount() const
	{
		return m_peerAssets.m_sceneAssets->environment().mipLevels;
	}

	uint64_t LightUniforms::getIBLEnvironmentEstimatedBytes() const
	{
		return m_peerAssets.m_sceneAssets->environment().estimatedBytes;
	}

	const std::string& LightUniforms::getIBLEnvironmentPath() const
	{
		return m_peerAssets.m_sceneAssets->environmentPath();
	}

	const std::string& LightUniforms::getIBLEnvironmentStatus() const
	{
		return m_peerAssets.m_sceneAssets->environment().status;
	}

	void LightUniforms::updateLightCoarseCullingResources(uint32_t frameIndex,
	                                                     const shaderio::LightCoarseCullingUniforms& uniforms)
	{
		if (m_peerAssets.m_resourceBinding.light != nullptr)
		{
			m_peerAssets.m_resourceBinding.light->updatePointLights(frameIndex, m_testPointLights);
			m_peerAssets.m_resourceBinding.light->updateSpotLights(frameIndex, m_testSpotLights);
			m_peerAssets.m_resourceBinding.light->updateCoarseCullingUniforms(frameIndex, uniforms);
		}
	}

}
